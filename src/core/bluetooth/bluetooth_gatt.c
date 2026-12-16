#include "core_sdk/bluetooth_gatt.h"
#include "core/bluetooth/bluetooth_internal.h"
#include "sdkconfig.h"

#if CONFIG_BT_NIMBLE_ENABLED && CONFIG_BT_NIMBLE_ROLE_CENTRAL && CONFIG_BT_NIMBLE_GATT_CLIENT
#include <stdlib.h>
#include <string.h>
#include "core/process/process.h"
#include "core_sdk/permission.h"
#include "core_sdk/runtime.h"
#include "freertos/FreeRTOS.h"
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"

#define GATT_QUEUE 8
typedef enum { IDLE, DISCOVER, READ_VALUE, WATCH, UNWATCH, RESTORE, WRITE_VALUE } gatt_op_t;
typedef struct {
    uint16_t cccd;
    uint8_t index, previous[2];
    bool enabled, changed;
} gatt_watch_t;

typedef struct {
    bluetooth_gatt__item_t items[BRUCE_GATT_MAX_ITEMS];
    uint16_t ends[BRUCE_GATT_MAX_ITEMS];
    int count, services, index;
    uint8_t payload[BRUCE_GATT_SHORT_WRITE], follow_up[BRUCE_GATT_SHORT_WRITE];
    size_t write_length;
    uint32_t delay_ms;
    uint64_t write_deadline;
    gatt_watch_t watches[BRUCE_GATT_MAX_WATCHES], *watch;
    bluetooth_gatt__value_t value, queue[GATT_QUEUE];
    unsigned first, queued;
    bruce_process_id_t owner;
    bruce_resource_id_t resource;
    uintptr_t token;
    gatt_op_t op;
    bruce_result_t result;
    bool closing, running;
} gatt_session_t;

/* The host task runs all GATT calls and frees the session. Application
 * tasks submit one request at a time and only copy completed results.
 * No callback ever holds a pointer into an application buffer. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static struct ble_npl_event s_work;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uintptr_t s_token;
static gatt_session_t *s;

/* Only the host accesses the active follow-up. Keep it separate from
 * requests so the timer can fire while another operation is in flight. */
static struct ble_npl_callout s_timer;
static bool s_timer_ready;
static uint16_t s_pending;
static uint8_t s_bytes[BRUCE_GATT_SHORT_WRITE];
static size_t s_length;

static void gatt__expire(struct ble_npl_event *event) {
    if (!s_pending) return;
    (void)ble_gattc_write_no_rsp_flat(s_conn, s_pending, s_bytes, s_length);
    s_pending = 0;
    ble_npl_callout_stop(&s_timer);
}

static bruce_result_t gatt__write(void) {
    uint16_t handle = s->items[s->index].handle;
    if (s_pending && s_pending != handle) return BRUCE_ERR_BUSY;
    if (s->delay_ms) {
        if (runtime__now() >= s->write_deadline) return BRUCE_ERR_TIMEOUT;
        if (!s_timer_ready || ble_npl_callout_reset(&s_timer, ble_npl_time_ms_to_ticks32(s->delay_ms))) {
            gatt__expire(NULL);
            return BRUCE_ERR_IO;
        }
        s_pending = handle;
        s_length = s->write_length;
        memcpy(s_bytes, s->follow_up, s_length);
    }
    if (ble_gattc_write_no_rsp_flat(s_conn, handle, s->payload, s->write_length)) {
        gatt__expire(NULL);
        return BRUCE_ERR_IO;
    }
    if (!s->delay_ms && s_pending) {
        s_pending = 0;
        ble_npl_callout_stop(&s_timer);
    }
    return BRUCE_OK;
}

static void gatt__queue(void) {
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_work);
}

static bool gatt__current(uint16_t conn, void *arg) {
    return s && s_conn == conn && s->token == (uintptr_t)arg;
}

static void gatt__free(void) {
    portENTER_CRITICAL(&s_lock);
    gatt_session_t *old = s;
    s = NULL;
    portEXIT_CRITICAL(&s_lock);
    free(old);
}

void bluetooth_gatt__connected(uint16_t conn) {
    portENTER_CRITICAL(&s_lock);
    s_conn = conn;
    portEXIT_CRITICAL(&s_lock);
}

void bluetooth_gatt__disconnected(void) {
    s_pending = 0;
    if (s_timer_ready) ble_npl_callout_stop(&s_timer);
    portENTER_CRITICAL(&s_lock);
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    portEXIT_CRITICAL(&s_lock);
    gatt__free();
}

static bruce_result_t gatt__error(int status) {
    if (status == BLE_HS_EBUSY || status == BLE_HS_EALREADY) return BRUCE_ERR_BUSY;
    if (status == BLE_HS_ENOTCONN) return BRUCE_ERR_NOT_FOUND;
    if (status == BLE_HS_ETIMEOUT) return BRUCE_ERR_TIMEOUT;
    if (status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_ENC) ||
        status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_AUTHEN) ||
        status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_AUTHOR) ||
        status == BLE_HS_ATT_ERR(BLE_ATT_ERR_READ_NOT_PERMITTED)) return BRUCE_ERR_PERMISSION;
    return BRUCE_ERR_IO;
}

static void gatt__finish(bruce_result_t result) {
    portENTER_CRITICAL(&s_lock);
    s->result = result;
    s->op = IDLE;
    s->running = false;
    bool closing = s->closing;
    portEXIT_CRITICAL(&s_lock);
    if (closing) gatt__queue();
}

static void gatt__started(int rc) {
    if (rc) gatt__finish(gatt__error(rc));
}

static int gatt__characteristic(uint16_t conn, const struct ble_gatt_error *err,
                                const struct ble_gatt_chr *chr, void *arg) {
    if (!gatt__current(conn, arg)) return BLE_HS_EDONE;
    if (err->status) {
        gatt__finish(err->status == BLE_HS_EDONE ? BRUCE_OK : gatt__error(err->status));
        return 0;
    }
    int service = 0;
    while (service < s->services && chr->def_handle > s->ends[service]) ++service;
    if (service == s->services || chr->def_handle < s->items[service].handle) return 0;
    if (s->count == BRUCE_GATT_MAX_ITEMS) {
        gatt__finish(BRUCE_ERR_RESOURCE_LIMIT);
        return BLE_HS_EDONE;
    }
    int i = s->count++;
    if (i > s->services && s->items[i - 1].service == service) s->ends[i - 1] = chr->def_handle - 1;
    s->ends[i] = s->ends[service];
    bluetooth_gatt__item_t *item = &s->items[i];
    item->service = service;
    item->handle = chr->val_handle;
    item->properties = chr->properties;
    ble_uuid_to_str(&chr->uuid.u, item->uuid);
    uint16_t uuid = ble_uuid_u16(&chr->uuid.u);
    item->restricted = uuid == 0x2a4d || uuid == 0x2a22 || uuid == 0x2a33;
    return 0;
}

static int gatt__service(uint16_t conn, const struct ble_gatt_error *err,
                         const struct ble_gatt_svc *svc, void *arg) {
    if (!gatt__current(conn, arg)) return BLE_HS_EDONE;
    if (err->status == BLE_HS_EDONE) {
        s->services = s->count;
        if (!s->services) gatt__finish(BRUCE_ERR_NOT_FOUND);
        else gatt__started(ble_gattc_disc_all_chrs(conn, 1, UINT16_MAX, gatt__characteristic, arg));
    } else if (err->status) gatt__finish(gatt__error(err->status));
    else if (s->count == BRUCE_GATT_MAX_ITEMS) {
        gatt__finish(BRUCE_ERR_RESOURCE_LIMIT);
        return BLE_HS_EDONE;
    } else {
        int i = s->count++;
        s->items[i].handle = svc->start_handle;
        s->items[i].service = i;
        s->ends[i] = svc->end_handle;
        ble_uuid_to_str(&svc->uuid.u, s->items[i].uuid);
    }
    return 0;
}

static int gatt__value(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg) {
    if (!gatt__current(conn, arg)) return BLE_HS_EDONE;
    if (err->status) {
        s->value.time_ms = runtime__now();
        gatt__finish(err->status == BLE_HS_EDONE ? BRUCE_OK : gatt__error(err->status));
        return 0;
    }
    size_t n = OS_MBUF_PKTLEN(attr->om);
    if (attr->offset != s->value.length || n > sizeof(s->value.data) - attr->offset ||
        os_mbuf_copydata(attr->om, 0, n, s->value.data + attr->offset)) {
        gatt__finish(BRUCE_ERR_IO);
        return BLE_HS_EDONE;
    }
    s->value.length += n;
    return 0;
}

static int gatt__written(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg) {
    if (!gatt__current(conn, arg)) return BLE_HS_EDONE;
    if (!err->status) {
        s->watch->enabled = s->op == WATCH;
        s->watch->changed = s->watch->enabled;
    }
    gatt__finish(err->status ? gatt__error(err->status) : BRUCE_OK);
    return 0;
}

/* Preserve subscriptions that were present before Explorer opened. */
static int gatt__previous(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg) {
    if (!gatt__current(conn, arg)) return BLE_HS_EDONE;
    gatt_watch_t *w = s->watch;
    if (err->status || OS_MBUF_PKTLEN(attr->om) != 2 || os_mbuf_copydata(attr->om, 0, 2, w->previous)) {
        gatt__finish(gatt__error(err->status));
    } else if (w->previous[0] & 3) {
        w->enabled = true;
        gatt__finish(BRUCE_OK);
    } else {
        uint8_t config[2] = {(s->items[w->index].properties & BRUCE_GATT_NOTIFY) ? 1 : 2, 0};
        gatt__started(ble_gattc_write_flat(conn, w->cccd, config, sizeof(config), gatt__written, arg));
    }
    return 0;
}

static int gatt__descriptor(uint16_t conn, const struct ble_gatt_error *err, uint16_t handle,
                            const struct ble_gatt_dsc *dsc, void *arg) {
    if (!gatt__current(conn, arg)) return BLE_HS_EDONE;
    if (!err->status) {
        if (ble_uuid_u16(&dsc->uuid.u) == 0x2902) s->watch->cccd = dsc->handle;
    } else if (err->status != BLE_HS_EDONE) gatt__finish(gatt__error(err->status));
    else if (!s->watch->cccd) gatt__finish(BRUCE_ERR_UNSUPPORTED);
    else gatt__started(ble_gattc_read(conn, s->watch->cccd, gatt__previous, arg));
    return 0;
}

static void gatt__run(struct ble_npl_event *event) {
    portENTER_CRITICAL(&s_lock);
    gatt_op_t op = s ? s->op : IDLE;
    bool closing = s && s->closing;
    bool running = s && s->running;
    if (s && !running && (closing || op != IDLE)) s->running = true;
    portEXIT_CRITICAL(&s_lock);
    if (running || (!closing && op == IDLE)) return;
    void *arg = (void *)s->token;
    if (closing) {
        gatt__expire(NULL);
        for (size_t i = 0; i < BRUCE_GATT_MAX_WATCHES; i++) {
            gatt_watch_t *w = &s->watches[i];
            if (!w->changed) continue;
            w->changed = false;
            s->watch = w;
            s->op = RESTORE;
            gatt__started(ble_gattc_write_flat(s_conn, w->cccd, w->previous, 2, gatt__written, arg));
            return;
        }
        gatt__free();
        return;
    }
    if (op == DISCOVER) {
        gatt__started(ble_gattc_disc_all_svcs(s_conn, gatt__service, arg));
        return;
    }
    if (op == WRITE_VALUE) {
        gatt__finish(gatt__write());
        return;
    }
    uint16_t handle = s->items[s->index].handle;
    if (op == READ_VALUE) {
        s->value.index = s->index;
        s->value.length = 0;
        gatt__started(ble_gattc_read_long(s_conn, handle, 0, gatt__value, arg));
        return;
    }
    gatt_watch_t *available = NULL;
    for (size_t i = 0; i < BRUCE_GATT_MAX_WATCHES; i++) {
        gatt_watch_t *w = &s->watches[i];
        if (!w->enabled) available = w;
        else if (w->index == s->index) {
            if (op == WATCH) gatt__finish(BRUCE_OK);
            else if (!w->changed) {
                w->enabled = false;
                gatt__finish(BRUCE_OK);
            } else {
                s->watch = w;
                gatt__started(ble_gattc_write_flat(s_conn, w->cccd, w->previous, 2, gatt__written, arg));
            }
            return;
        }
    }
    if (op == UNWATCH) gatt__finish(BRUCE_OK);
    else if (!available) gatt__finish(BRUCE_ERR_RESOURCE_LIMIT);
    else if (s->ends[s->index] <= handle) gatt__finish(BRUCE_ERR_UNSUPPORTED);
    else {
        s->watch = available;
        *available = (gatt_watch_t){.index = s->index};
        gatt__started(ble_gattc_disc_all_dscs(s_conn, handle, s->ends[s->index], gatt__descriptor, arg));
    }
}

void bluetooth_gatt__init(void) {
    ble_npl_event_init(&s_work, gatt__run, NULL);
    s_timer_ready = !ble_npl_callout_init(&s_timer, nimble_port_get_dflt_eventq(), gatt__expire, NULL);
}

void bluetooth_gatt__notify(uint16_t handle, const struct os_mbuf *value) {
    portENTER_CRITICAL(&s_lock);
    bool active = s && !s->closing;
    portEXIT_CRITICAL(&s_lock);
    if (!active) return;
    for (size_t i = 0; i < BRUCE_GATT_MAX_WATCHES; i++) {
        gatt_watch_t *w = &s->watches[i];
        if (!w->enabled || s->items[w->index].handle != handle) continue;
        size_t n = OS_MBUF_PKTLEN(value);
        if (n > BRUCE_GATT_MAX_VALUE) return;
        uint64_t now = runtime__now();
        portENTER_CRITICAL(&s_lock);
        bluetooth_gatt__value_t *v = &s->queue[(s->first + s->queued) % GATT_QUEUE];
        if (!os_mbuf_copydata(value, 0, n, v->data)) {
            v->index = w->index;
            v->time_ms = now;
            v->length = n;
            if (s->queued == GATT_QUEUE) s->first = (s->first + 1) % GATT_QUEUE;
            else ++s->queued;
        }
        portEXIT_CRITICAL(&s_lock);
        return;
    }
}

static void gatt__cleanup(void *context) {
    portENTER_CRITICAL(&s_lock);
    bool active = s && s->token == (uintptr_t)context && !s->closing;
    if (active) s->closing = true;
    portEXIT_CRITICAL(&s_lock);
    if (active) gatt__queue();
}

void bluetooth_gatt__close(void) {
    bruce_process_id_t owner = process__current_id();
    portENTER_CRITICAL(&s_lock);
    uintptr_t token = s && s->owner == owner ? s->token : 0;
    bruce_resource_id_t resource = token ? s->resource : BRUCE_RESOURCE_ID_INVALID;
    portEXIT_CRITICAL(&s_lock);
    if (!token) return;
    gatt__cleanup((void *)token);
    (void)process_registry__resource_release_exact(resource, (void *)token);
}

static bruce_result_t gatt__wait(uintptr_t token, bluetooth_gatt__value_t *out) {
    uint64_t deadline = runtime__now() + 10000;
    gatt__queue();
    for (;;) {
        portENTER_CRITICAL(&s_lock);
        bool valid = s && s->token == token && !s->closing;
        bool done = valid && s->op == IDLE;
        bruce_result_t result = valid ? s->result : BRUCE_ERR_NOT_FOUND;
        if (done && result == BRUCE_OK && out) *out = s->value;
        portEXIT_CRITICAL(&s_lock);
        if (!valid || done) return result;
        if (runtime__now() >= deadline || runtime__delay(20) != BRUCE_OK) {
            bluetooth_gatt__close();
            return runtime__now() >= deadline ? BRUCE_ERR_TIMEOUT : BRUCE_ERR_CANCELLED;
        }
    }
}

int bluetooth_gatt__open(void) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_BT);
    if (result != BRUCE_OK) return result;
    bruce_process_id_t owner = process__current_id();
    if (owner == BRUCE_PROCESS_ID_INVALID) return BRUCE_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_lock);
    if (s && s->owner == owner && !s->closing && s->op == IDLE) {
        int count = s->count;
        portEXIT_CRITICAL(&s_lock);
        return count;
    }
    if (s || s_conn == BLE_HS_CONN_HANDLE_NONE) {
        result = s ? BRUCE_ERR_BUSY : BRUCE_ERR_NOT_FOUND;
        portEXIT_CRITICAL(&s_lock);
        return result;
    }
    uintptr_t token = ++s_token;
    if (!token) token = ++s_token;
    portEXIT_CRITICAL(&s_lock);
    gatt_session_t *session = calloc(1, sizeof(*session));
    if (!session) return BRUCE_ERR_NO_MEMORY;
    session->owner = owner;
    session->token = token;
    session->op = DISCOVER;
    session->resource = process_registry__resource_register(gatt__cleanup, (void *)token);
    if (session->resource == BRUCE_RESOURCE_ID_INVALID) {
        free(session);
        return BRUCE_ERR_RESOURCE_LIMIT;
    }
    portENTER_CRITICAL(&s_lock);
    if (s || s_conn == BLE_HS_CONN_HANDLE_NONE) result = s ? BRUCE_ERR_BUSY : BRUCE_ERR_NOT_FOUND;
    else s = session;
    portEXIT_CRITICAL(&s_lock);
    if (result != BRUCE_OK) {
        (void)process_registry__resource_release_exact(session->resource, (void *)token);
        free(session);
        return result;
    }
    result = gatt__wait(token, NULL);
    if (result != BRUCE_OK) {
        bluetooth_gatt__close();
        return result;
    }
    portENTER_CRITICAL(&s_lock);
    int count = s && s->token == token ? s->count : BRUCE_ERR_NOT_FOUND;
    portEXIT_CRITICAL(&s_lock);
    return count;
}

bruce_result_t bluetooth_gatt__write(int index, const uint8_t *data, size_t length,
                                     const uint8_t *follow_up, uint32_t delay_ms) {
    if (!data || !length || length > BRUCE_GATT_SHORT_WRITE || (!!follow_up != !!delay_ms) ||
        delay_ms > 60000) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t result = permission__check(BRUCE_PERMISSION_BT);
    if (result != BRUCE_OK) return result;
    bruce_process_id_t owner = process__current_id();
    uint64_t deadline = runtime__now() + delay_ms;
    uintptr_t token = 0;
    portENTER_CRITICAL(&s_lock);
    if (!s || s->closing || s->owner != owner) result = BRUCE_ERR_INVALID_STATE;
    else if (s->op != IDLE) result = BRUCE_ERR_BUSY;
    else if (index < 0 || index >= s->count) result = BRUCE_ERR_INVALID_ARGUMENT;
    else if (s->items[index].restricted) result = BRUCE_ERR_PERMISSION;
    else if (!(s->items[index].properties & BRUCE_GATT_WRITE_NO_RESPONSE)) result = BRUCE_ERR_UNSUPPORTED;
    else {
        s->index = index;
        s->op = WRITE_VALUE;
        s->write_deadline = deadline;
        s->delay_ms = delay_ms;
        s->write_length = length;
        memcpy(s->payload, data, length);
        if (follow_up) memcpy(s->follow_up, follow_up, length);
        token = s->token;
    }
    portEXIT_CRITICAL(&s_lock);
    return token ? gatt__wait(token, NULL) : result;
}

static bruce_result_t gatt__request(gatt_op_t op, int index, bluetooth_gatt__item_t *item,
                                    bluetooth_gatt__value_t *value) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_BT);
    if (result != BRUCE_OK) return result;
    bruce_process_id_t owner = process__current_id();
    uintptr_t token = 0;
    portENTER_CRITICAL(&s_lock);
    if (!s || s->closing || s->owner != owner) result = BRUCE_ERR_INVALID_STATE;
    else if (s->op != IDLE) result = BRUCE_ERR_BUSY;
    else if (op == IDLE && value) {
        if (!s->queued) result = BRUCE_ERR_TIMEOUT;
        else {
            *value = s->queue[s->first];
            s->first = (s->first + 1) % GATT_QUEUE;
            --s->queued;
        }
    } else if (index < 0 || index >= s->count) result = BRUCE_ERR_INVALID_ARGUMENT;
    else if (item) *item = s->items[index];
    else if (s->items[index].restricted) result = BRUCE_ERR_PERMISSION;
    else {
        unsigned mask = op == READ_VALUE ? BRUCE_GATT_READ : BRUCE_GATT_NOTIFY | BRUCE_GATT_INDICATE;
        if (!(s->items[index].properties & mask)) result = BRUCE_ERR_UNSUPPORTED;
        else {
            s->index = index;
            s->op = op;
            token = s->token;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return token ? gatt__wait(token, value) : result;
}

bruce_result_t bluetooth_gatt__item(int index, bluetooth_gatt__item_t *out) {
    return out ? gatt__request(IDLE, index, out, NULL) : BRUCE_ERR_INVALID_ARGUMENT;
}
bruce_result_t bluetooth_gatt__read(int index, bluetooth_gatt__value_t *out) {
    return out ? gatt__request(READ_VALUE, index, NULL, out) : BRUCE_ERR_INVALID_ARGUMENT;
}
bruce_result_t bluetooth_gatt__watch(int index, bool enable) {
    return gatt__request(enable ? WATCH : UNWATCH, index, NULL, NULL);
}
bruce_result_t bluetooth_gatt__take(bluetooth_gatt__value_t *out) {
    return out ? gatt__request(IDLE, 0, NULL, out) : BRUCE_ERR_INVALID_ARGUMENT;
}
#else
bruce_result_t bluetooth_gatt__write(int index, const uint8_t *data, size_t length,
                                     const uint8_t *follow_up, uint32_t delay_ms) { return BRUCE_ERR_UNSUPPORTED; }
void bluetooth_gatt__init(void) {}
void bluetooth_gatt__connected(uint16_t conn) {}
void bluetooth_gatt__disconnected(void) {}
void bluetooth_gatt__notify(uint16_t handle, const struct os_mbuf *value) {}
int bluetooth_gatt__open(void) { return BRUCE_ERR_UNSUPPORTED; }
void bluetooth_gatt__close(void) {}
bruce_result_t bluetooth_gatt__item(int index, bluetooth_gatt__item_t *out) { return BRUCE_ERR_UNSUPPORTED; }
bruce_result_t bluetooth_gatt__read(int index, bluetooth_gatt__value_t *out) { return BRUCE_ERR_UNSUPPORTED; }
bruce_result_t bluetooth_gatt__watch(int index, bool enable) { return BRUCE_ERR_UNSUPPORTED; }
bruce_result_t bluetooth_gatt__take(bluetooth_gatt__value_t *out) { return BRUCE_ERR_UNSUPPORTED; }
#endif
