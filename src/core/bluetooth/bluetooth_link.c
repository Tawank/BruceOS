#include "core_sdk/bluetooth.h"
#include "core_sdk/permission.h"
#include "core/bluetooth/bluetooth_internal.h"
#include "sdkconfig.h"

#if CONFIG_BT_NIMBLE_ENABLED && CONFIG_BT_NIMBLE_ROLE_CENTRAL && CONFIG_BT_NIMBLE_GATT_CLIENT
#include "core/hid/hid_keyboard.h"
#include "core/hid/hid_gamepad.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "host/ble_hs.h"
#include "host/ble_esp_gap.h"
#include "nimble/nimble_port.h"

/* Only the NimBLE host task touches the connection and GATT procedure.
 * Applications submit requests and read snapshots under a short lock. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bluetooth__link_t s_link;
static struct ble_npl_event s_start, s_cancel;
static struct ble_npl_callout s_timeout;
static bool s_initialized;
static bool s_allow_input;
static bool s_finding;
static ble_addr_t s_target;
static uint8_t s_own_type;
static uint16_t s_handle = BLE_HS_CONN_HANDLE_NONE;
static hid_keyboard_t s_keyboard;
static hid_gamepad_state_t s_gamepad;

/* Report Map is a single ATT attribute (at most 512 bytes). Reuse its
 * buffer for incoming reports once discovery has finished. */
#define LINK_MAX_REPORTS 16
typedef struct {
    uint16_t value, end;
} link_report_t;

static struct {
    uint16_t first, last, map, cccd, reference;
    link_report_t reports[LINK_MAX_REPORTS];
    size_t count, current, map_size;
    uint8_t data[513];
    bool has_keyboard, has_gamepad;
    uint8_t keyboard_id, gamepad_id;
    uint16_t keyboard_handle, gamepad_handle;
    size_t gamepad_size;
    hid_gamepad_layout_t layout;
} s_hid;

static bluetooth__link_state_t link__state(void) {
    portENTER_CRITICAL(&s_lock);
    bluetooth__link_state_t state = s_link.state;
    portEXIT_CRITICAL(&s_lock);
    return state;
}

static void link__advance(bluetooth__link_state_t state) {
    if (state == BLUETOOTH_LINK_READY) ble_npl_callout_stop(&s_timeout);
    if (state == BLUETOOTH_LINK_READY) bluetooth_gatt__connected(s_handle);
    portENTER_CRITICAL(&s_lock);
    if (s_link.state != BLUETOOTH_LINK_CLOSING) s_link.state = state;
    portEXIT_CRITICAL(&s_lock);
}

static void link__closed(bruce_result_t result) {
    bluetooth_gatt__disconnected();
    ble_npl_callout_stop(&s_timeout);
    hid_keyboard__release_all(&s_keyboard);
    hid_gamepad__inject(&s_gamepad, &(hid_gamepad_state_t){0}, true);
    memset(&s_gamepad, 0, sizeof(s_gamepad));
    s_handle = BLE_HS_CONN_HANDLE_NONE;
    portENTER_CRITICAL(&s_lock);
    if (s_link.state != BLUETOOTH_LINK_CLOSING) s_link.result = result;
    s_link.gamepad = false;
    s_link.state = BLUETOOTH_LINK_IDLE;
    portEXIT_CRITICAL(&s_lock);
}

static void link__close(bruce_result_t result) {
    portENTER_CRITICAL(&s_lock);
    if (s_link.state != BLUETOOTH_LINK_CLOSING) s_link.result = result;
    s_link.state = BLUETOOTH_LINK_CLOSING;
    portEXIT_CRITICAL(&s_lock);
    if (s_finding) {
        if (ble_gap_disc_cancel() == 0) {
            s_finding = false;
            link__closed(result);
        }
    } else if (s_handle == BLE_HS_CONN_HANDLE_NONE) {
        (void)ble_gap_conn_cancel();
    } else {
        int rc = ble_gap_terminate(s_handle, BLE_ERR_REM_USER_CONN_TERM);
        if (rc == BLE_HS_ENOTCONN) link__closed(result);
        else if (rc && rc != BLE_HS_EALREADY)
            (void)ble_npl_callout_reset(&s_timeout, ble_npl_time_ms_to_ticks32(500));
    }
}

static void link__cancel(struct ble_npl_event *event) {
    if (link__state() == BLUETOOTH_LINK_CLOSING) link__close(BRUCE_OK);
}

static void link__timeout(struct ble_npl_event *event) {
    bluetooth__link_state_t state = link__state();
    if (state == BLUETOOTH_LINK_CLOSING) link__close(BRUCE_OK);
    else if (state == BLUETOOTH_LINK_PAIRING || state == BLUETOOTH_LINK_DISCOVERING)
        link__close(BRUCE_ERR_TIMEOUT);
}

static bool link__discovering(uint16_t conn) {
    return conn == s_handle && link__state() == BLUETOOTH_LINK_DISCOVERING;
}

/* A peripheral can expose HID without being a keyboard. Leave its generic
 * connection intact unless the caller explicitly required a keyboard. */
static void link__generic(void) {
    if (s_link.mode == BLUETOOTH_LINK_KEYBOARD) link__close(BRUCE_ERR_UNSUPPORTED);
    else link__advance(BLUETOOTH_LINK_READY);
}

static void link__next_report(void);

static int link__subscribed(uint16_t conn, const struct ble_gatt_error *error,
                            struct ble_gatt_attr *attr, void *arg) {
    if (!link__discovering(conn)) return 0;
    if (error->status) {
        link__close(BRUCE_ERR_IO);
        return 0;
    }
    uint16_t *handle = arg;
    *handle = s_hid.reports[s_hid.current].value;
    ++s_hid.current;
    link__next_report();
    return 0;
}

/* All three Bruce inputs have the same characteristic UUID. Match each
 * Report Reference to the application collection in the peer's map. */
static int link__reference(uint16_t conn, const struct ble_gatt_error *error,
                           struct ble_gatt_attr *attr, void *arg) {
    if (!link__discovering(conn)) return 0;
    uint8_t ref[2];
    uint16_t *handle = NULL;
    if (!error->status && OS_MBUF_PKTLEN(attr->om) == sizeof(ref) &&
        !os_mbuf_copydata(attr->om, 0, sizeof(ref), ref) && ref[1] == 1) {
        if (s_hid.has_keyboard && ref[0] == s_hid.keyboard_id && !s_hid.keyboard_handle) {
            handle = &s_hid.keyboard_handle;
        } else if (s_hid.has_gamepad && !s_hid.gamepad_handle) {
            size_t bytes = hid_gamepad__report_size(&s_hid.layout, ref[0]);
            if (bytes && bytes <= 512) {
                s_hid.gamepad_size = bytes;
                s_hid.gamepad_id = ref[0];
                handle = &s_hid.gamepad_handle;
            }
        }
    }
    const uint8_t enable[] = {1, 0};
    if (!handle) {
        ++s_hid.current;
        link__next_report();
    } else if (ble_gattc_write_flat(conn, s_hid.cccd, enable, sizeof(enable), link__subscribed, handle)) {
        link__close(BRUCE_ERR_IO);
    }
    return 0;
}

static int link__descriptor(uint16_t conn, const struct ble_gatt_error *error, uint16_t value,
                            const struct ble_gatt_dsc *dsc, void *arg) {
    if (!link__discovering(conn)) return 0;
    if (!error->status) {
        uint16_t uuid = ble_uuid_u16(&dsc->uuid.u);
        if (uuid == 0x2902) s_hid.cccd = dsc->handle;
        if (uuid == 0x2908) s_hid.reference = dsc->handle;
    } else if (error->status != BLE_HS_EDONE) link__close(BRUCE_ERR_IO);
    else if (!s_hid.cccd || !s_hid.reference) {
        ++s_hid.current;
        link__next_report();
    } else if (ble_gattc_read(conn, s_hid.reference, link__reference, NULL)) link__close(BRUCE_ERR_IO);
    return 0;
}

static void link__next_report(void) {
    while (s_hid.current < s_hid.count &&
           ((s_hid.has_keyboard && !s_hid.keyboard_handle) || (s_hid.has_gamepad && !s_hid.gamepad_handle))) {
        link_report_t report = s_hid.reports[s_hid.current];
        uint16_t end = report.end ? report.end : s_hid.last;
        if (end <= report.value) {
            ++s_hid.current;
            continue;
        }
        s_hid.cccd = s_hid.reference = 0;
        if (ble_gattc_disc_all_dscs(s_handle, report.value, end, link__descriptor, NULL))
            link__close(BRUCE_ERR_IO);
        return;
    }
    if (!s_hid.keyboard_handle && !s_hid.gamepad_handle) {
        link__generic();
        return;
    }
    portENTER_CRITICAL(&s_lock);
    if (s_hid.keyboard_handle) s_link.mode = BLUETOOTH_LINK_KEYBOARD;
    s_link.gamepad = s_hid.gamepad_handle != 0;
    portEXIT_CRITICAL(&s_lock);
    link__advance(BLUETOOTH_LINK_READY);
}

static int link__map(uint16_t conn, const struct ble_gatt_error *error,
                     struct ble_gatt_attr *attr, void *arg) {
    if (!link__discovering(conn)) return 0;
    if (!error->status) {
        size_t size = OS_MBUF_PKTLEN(attr->om);
        if (attr->offset != s_hid.map_size || size > 512 - s_hid.map_size ||
            os_mbuf_copydata(attr->om, 0, size, s_hid.data + s_hid.map_size)) {
            link__close(BRUCE_ERR_IO);
            return BLE_HS_EINVAL;
        }
        s_hid.map_size += size;
        return 0;
    }
    if (error->status != BLE_HS_EDONE) {
        link__generic();
        return 0;
    }
    static const uint8_t keyboard[] = {0x05, 0x01, 0x09, 0x06, 0xa1, 0x01};
    s_hid.has_keyboard = s_hid.map_size >= 8 && !memcmp(s_hid.data, keyboard, sizeof(keyboard));
    if (s_hid.has_keyboard && s_hid.data[6] == 0x85) s_hid.keyboard_id = s_hid.data[7];
    s_hid.has_gamepad = s_link.mode == BLUETOOTH_LINK_CONNECT &&
                        hid_gamepad__parse(&s_hid.layout, s_hid.data, s_hid.map_size);
    link__next_report();
    return 0;
}

static int link__characteristic(uint16_t conn, const struct ble_gatt_error *error,
                                const struct ble_gatt_chr *chr, void *arg) {
    if (!link__discovering(conn)) return 0;
    if (!error->status) {
        if (s_hid.count) {
            link_report_t *previous = &s_hid.reports[s_hid.count - 1];
            if (!previous->end) previous->end = chr->def_handle - 1;
        }
        uint16_t uuid = ble_uuid_u16(&chr->uuid.u);
        if (uuid == 0x2a4b) s_hid.map = chr->val_handle;
        if (uuid == 0x2a4d && (chr->properties & BLE_GATT_CHR_PROP_NOTIFY) && s_hid.count < LINK_MAX_REPORTS)
            s_hid.reports[s_hid.count++].value = chr->val_handle;
    } else if (error->status != BLE_HS_EDONE) link__close(BRUCE_ERR_IO);
    else if (!s_hid.map || !s_hid.count) link__generic();
    else if (ble_gattc_read_long(conn, s_hid.map, 0, link__map, NULL)) link__close(BRUCE_ERR_IO);
    return 0;
}

static void link__read_hid(void) {
    link__advance(BLUETOOTH_LINK_DISCOVERING);
    if (ble_gattc_disc_all_chrs(s_handle, s_hid.first, s_hid.last, link__characteristic, NULL))
        link__close(BRUCE_ERR_IO);
}

static void link__secure(void) {
    struct ble_gap_conn_desc peer;
    if (!ble_gap_conn_find(s_handle, &peer) && peer.sec_state.encrypted) {
        if (s_link.mode == BLUETOOTH_LINK_PAIR) link__advance(BLUETOOTH_LINK_READY);
        else link__read_hid();
        return;
    }
    link__advance(BLUETOOTH_LINK_PAIRING);
    int rc = ble_gap_security_initiate(s_handle);
    if (rc && rc != BLE_HS_EALREADY) link__close(BRUCE_ERR_IO);
}

static int link__service(uint16_t conn, const struct ble_gatt_error *error,
                         const struct ble_gatt_svc *service, void *arg) {
    if (!link__discovering(conn)) return 0;
    if (!error->status) {
        s_hid.first = service->start_handle;
        s_hid.last = service->end_handle;
    } else if (error->status != BLE_HS_EDONE) link__close(BRUCE_ERR_IO);
    else if (!s_hid.first) link__generic();
    else link__secure();
    return 0;
}

static int link__gap(struct ble_gap_event *event, void *arg) {
    struct ble_gap_conn_desc peer;
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT: {
            if (event->connect.status) {
                link__closed(event->connect.status == BLE_HS_ETIMEOUT ? BRUCE_ERR_TIMEOUT : BRUCE_ERR_IO);
                break;
            }
            s_handle = event->connect.conn_handle;
            if (link__state() == BLUETOOTH_LINK_CLOSING) {
                link__close(BRUCE_OK);
                break;
            }
            if (ble_npl_callout_reset(&s_timeout, ble_npl_time_ms_to_ticks32(20000))) {
                link__close(BRUCE_ERR_IO);
                break;
            }
            if (s_link.mode == BLUETOOTH_LINK_PAIR) link__secure();
            else if (!s_allow_input) link__generic();
            else {
                static const ble_uuid16_t hid = BLE_UUID16_INIT(0x1812);
                link__advance(BLUETOOTH_LINK_DISCOVERING);
                if (ble_gattc_disc_svc_by_uuid(s_handle, &hid.u, link__service, NULL))
                    link__close(BRUCE_ERR_IO);
            }
            break;
        }
        case BLE_GAP_EVENT_ENC_CHANGE:
            if (event->enc_change.conn_handle != s_handle) break;
            if (event->enc_change.status || ble_gap_conn_find(s_handle, &peer) || !peer.sec_state.encrypted) {
                link__close(BRUCE_ERR_PERMISSION);
            } else if (link__state() == BLUETOOTH_LINK_PAIRING) {
                if (s_link.mode == BLUETOOTH_LINK_PAIR) link__advance(BLUETOOTH_LINK_READY);
                else link__read_hid();
            }
            break;
        case BLE_GAP_EVENT_NOTIFY_RX: {
            if (link__state() != BLUETOOTH_LINK_READY || event->notify_rx.conn_handle != s_handle) break;
            uint16_t handle = event->notify_rx.attr_handle;
            struct os_mbuf *om = event->notify_rx.om;
            bluetooth_gatt__notify(handle, om);
            size_t size = OS_MBUF_PKTLEN(om);
            if (handle && handle == s_hid.keyboard_handle && size == 8 &&
                !os_mbuf_copydata(om, 0, size, s_hid.data)) {
                (void)hid_keyboard__report(&s_keyboard, s_hid.data, size);
            } else if (handle && handle == s_hid.gamepad_handle && size >= s_hid.gamepad_size && size <= 512) {
                /* GATT identifies the report by characteristic. The shared
                 * USB HID parser expects the ID prepended when present. */
                size_t prefix = s_hid.layout.report_ids ? 1 : 0;
                s_hid.data[0] = s_hid.gamepad_id;
                hid_gamepad_state_t state;
                if (!os_mbuf_copydata(om, 0, size, s_hid.data + prefix) &&
                    hid_gamepad__read(&s_hid.layout, s_hid.data, size + prefix, &state))
                    hid_gamepad__inject(&s_gamepad, &state, true);
            }
            break;
        }
        case BLE_GAP_EVENT_DISCONNECT:
            if (event->disconnect.conn.conn_handle == s_handle) link__closed(BRUCE_ERR_NOT_FOUND);
            break;
    }
    return 0;
}

static ble_addr_t link__address(const bluetooth__device_t *device) {
    ble_addr_t peer = {.type = device->address_type};
    for (size_t i = 0; i < sizeof(peer.val); i++)
        peer.val[i] = device->address[sizeof(peer.val) - 1 - i];
    return peer;
}

int bluetooth__bonded_devices(bluetooth__device_t *devices, size_t capacity) {
    if (!devices && capacity) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t result = permission__check(BRUCE_PERMISSION_BT);
    if (result != BRUCE_OK) return result;
    result = bluetooth__stack_init();
    if (result != BRUCE_OK) return result;
    ble_addr_t peers[CONFIG_BT_NIMBLE_MAX_BONDS];
    int count = 0;
    if (ble_store_util_bonded_peers(peers, &count, CONFIG_BT_NIMBLE_MAX_BONDS)) return BRUCE_ERR_IO;
    if ((size_t)count > capacity) count = (int)capacity;
    for (int i = 0; i < count; ++i) {
        devices[i] = (bluetooth__device_t){.address_type = peers[i].type};
        for (size_t j = 0; j < sizeof(peers[i].val); ++j)
            devices[i].address[j] = peers[i].val[sizeof(peers[i].val) - 1 - j];
    }
    return count;
}

bruce_result_t bluetooth__forget(const bluetooth__device_t *device) {
    if (!device || device->address_type > BLE_ADDR_RANDOM) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t result = permission__check(BRUCE_PERMISSION_BT);
    if (result != BRUCE_OK) return result;
    result = bluetooth__stack_init();
    if (result != BRUCE_OK) return result;
    ble_addr_t address = link__address(device);
    struct ble_gap_conn_desc peer;
    if (!ble_gap_conn_find_by_addr(&address, &peer)) {
        /* ble_gap_unpair terminates an active connection even if it then
         * finds no saved keys. Never disconnect an unbonded peer here. */
        if (!peer.sec_state.bonded) return BRUCE_ERR_NOT_FOUND;
        address = peer.peer_id_addr;
    }
    int rc = ble_gap_unpair(&address);
    if (!rc) return BRUCE_OK;
    if (rc == BLE_HS_ENOENT) return BRUCE_ERR_NOT_FOUND;
    return rc == BLE_HS_EBUSY ? BRUCE_ERR_BUSY : BRUCE_ERR_IO;
}

static void link__open(const ble_addr_t *peer, int32_t timeout_ms) {
    int rc = ble_gap_connect(s_own_type, peer, timeout_ms, NULL, link__gap, NULL);
    if (rc) link__closed(rc == BLE_HS_EBUSY || rc == BLE_HS_EALREADY ? BRUCE_ERR_BUSY : BRUCE_ERR_IO);
}

/* A saved identity is not necessarily the address being advertised now.
 * Match only the selected peer, never another keyboard with the same name. */
static bool link__matches(ble_addr_t address) {
    if (address.type == BLE_ADDR_PUBLIC_ID) address.type = BLE_ADDR_PUBLIC;
    if (address.type == BLE_ADDR_RANDOM_ID) address.type = BLE_ADDR_RANDOM;
    if (!ble_addr_cmp(&address, &s_target)) return true;
    if (!BLE_ADDR_IS_RPA(&address)) return false;
    ble_addr_t identity = {0};
    return ble_gap_rpa_resolve(address.val, identity.val, &identity.type) &&
           ble_addr_cmp(&identity, BLE_ADDR_ANY) && !ble_addr_cmp(&identity, &s_target);
}

static int link__find_event(struct ble_gap_event *event, void *arg) {
    if (!s_finding) return 0;
    if (event->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        s_finding = false;
        link__closed(BRUCE_ERR_NOT_FOUND);
    } else if (event->type == BLE_GAP_EVENT_DISC && link__state() == BLUETOOTH_LINK_CONNECTING) {
        const struct ble_gap_disc_desc *report = &event->disc;
        if (report->event_type != BLE_HCI_ADV_RPT_EVTYPE_ADV_IND &&
            report->event_type != BLE_HCI_ADV_RPT_EVTYPE_DIR_IND) return 0;
        if (!link__matches(report->addr)) return 0;
        ble_addr_t live = report->addr;
        if (ble_gap_disc_cancel() != 0) return 0;
        s_finding = false;
        link__open(&live, 4000);
    }
    return 0;
}

static void link__start(struct ble_npl_event *event) {
    if (link__state() == BLUETOOTH_LINK_CLOSING) {
        link__closed(BRUCE_OK);
        return;
    }
    memset(&s_hid, 0, sizeof(s_hid));
    s_target = link__address(&s_link.device);
    if (ble_hs_id_infer_auto(0, &s_own_type)) {
        link__closed(BRUCE_ERR_IO);
        return;
    }
    /* Address-only rows come from the bond store, including offline
     * devices. A short passive scan also finds peers outside the UI's
     * result limit. Live scan selections can connect directly. */
    struct ble_store_key_sec key = {.peer_addr = s_target};
    struct ble_store_value_sec keys;
    if (s_link.device.rssi == 0 &&
        (!ble_store_read_our_sec(&key, &keys) || !ble_store_read_peer_sec(&key, &keys))) {
        const struct ble_gap_disc_params params = {.passive = 1, .itvl = 0x30, .window = 0x30};
        s_finding = true;
        int rc = ble_gap_disc(s_own_type, 2500, &params, link__find_event, NULL);
        if (rc) {
            s_finding = false;
            link__closed(rc == BLE_HS_EBUSY || rc == BLE_HS_EALREADY ? BRUCE_ERR_BUSY : BRUCE_ERR_IO);
        }
        return;
    }
    link__open(&s_target, 10000);
}

bruce_result_t bluetooth__connect(const bluetooth__device_t *device, bluetooth__link_mode_t mode) {
    if (!device || device->address_type > BLE_ADDR_RANDOM || (unsigned)mode > BLUETOOTH_LINK_KEYBOARD)
        return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t result = permission__check(BRUCE_PERMISSION_BT);
    if (result != BRUCE_OK) return result;
    bool input = mode != BLUETOOTH_LINK_PAIR && permission__check(BRUCE_PERMISSION_INPUT) == BRUCE_OK;
    if (!input && mode == BLUETOOTH_LINK_KEYBOARD) return BRUCE_ERR_PERMISSION;
    result = bluetooth__stack_init();
    if (result != BRUCE_OK) return result;
    portENTER_CRITICAL(&s_lock);
    if (s_link.state != BLUETOOTH_LINK_IDLE) {
        portEXIT_CRITICAL(&s_lock);
        return BRUCE_ERR_BUSY;
    }
    s_allow_input = input;
    s_link = (bluetooth__link_t){.device = *device, .mode = mode, .state = BLUETOOTH_LINK_CONNECTING};
    s_link.device.name[BRUCE_BLUETOOTH_NAME_MAX] = 0;
    portEXIT_CRITICAL(&s_lock);
    struct ble_npl_eventq *queue = nimble_port_get_dflt_eventq();
    if (!s_initialized) {
        if (ble_npl_callout_init(&s_timeout, queue, link__timeout, NULL)) {
            portENTER_CRITICAL(&s_lock);
            s_link.state = BLUETOOTH_LINK_IDLE;
            portEXIT_CRITICAL(&s_lock);
            return BRUCE_ERR_NO_MEMORY;
        }
        ble_npl_event_init(&s_start, link__start, NULL);
        ble_npl_event_init(&s_cancel, link__cancel, NULL);
        portENTER_CRITICAL(&s_lock);
        s_initialized = true;
        portEXIT_CRITICAL(&s_lock);
    }
    ble_npl_eventq_put(queue, &s_start);
    return BRUCE_OK;
}

bruce_result_t bluetooth__link_status(bluetooth__link_t *out) {
    if (!out) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t result = permission__check(BRUCE_PERMISSION_BT);
    if (result != BRUCE_OK) return result;
    portENTER_CRITICAL(&s_lock);
    *out = s_link;
    portEXIT_CRITICAL(&s_lock);
    if (out->state == BLUETOOTH_LINK_READY) {
        ble_addr_t address = link__address(&out->device);
        struct ble_gap_conn_desc peer;
        out->bonded = !ble_gap_conn_find_by_addr(&address, &peer) && peer.sec_state.bonded;
    }
    return BRUCE_OK;
}

bruce_result_t bluetooth__disconnect(void) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_BT);
    if (result != BRUCE_OK) return result;
    portENTER_CRITICAL(&s_lock);
    bool cancel = s_link.state != BLUETOOTH_LINK_IDLE && s_link.state != BLUETOOTH_LINK_CLOSING;
    if (cancel) s_link.state = BLUETOOTH_LINK_CLOSING;
    bool enqueue = cancel && s_initialized;
    portEXIT_CRITICAL(&s_lock);
    if (enqueue) ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_cancel);
    return BRUCE_OK;
}
#else
int bluetooth__bonded_devices(bluetooth__device_t *devices, size_t capacity) { return BRUCE_ERR_UNSUPPORTED; }
bruce_result_t bluetooth__forget(const bluetooth__device_t *device) { return BRUCE_ERR_UNSUPPORTED; }
bruce_result_t bluetooth__connect(const bluetooth__device_t *device, bluetooth__link_mode_t mode) {
    return BRUCE_ERR_UNSUPPORTED;
}
bruce_result_t bluetooth__link_status(bluetooth__link_t *out) { return BRUCE_ERR_UNSUPPORTED; }
bruce_result_t bluetooth__disconnect(void) { return BRUCE_ERR_UNSUPPORTED; }
#endif
