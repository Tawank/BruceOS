/* Bruce as a Bluetooth LE keyboard, mouse and gamepad: the HID over GATT services, pairing, and
 * remembering it. Written on NimBLE directly: ESP-IDF's esp_hid device side
 * is several times the size and needs sdkconfig options that existing
 * per-board sdkconfig files would keep switched off. */

#include "core_sdk/bluetooth_hid_device.h"

#include <stdlib.h>
#include <string.h>

#include "core/bluetooth/bluetooth_internal.h"
#include "core_sdk/device.h"
#include "core_sdk/permission.h"
#include "core_sdk/process.h"
#include "sdkconfig.h"

#if CONFIG_BT_NIMBLE_ENABLED && CONFIG_BT_NIMBLE_ROLE_PERIPHERAL && CONFIG_BT_NIMBLE_GATT_SERVER &&          \
    !CONFIG_BT_NIMBLE_EXT_ADV

#include "core/process/process.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nvs.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "store/config/ble_store_config.h"

#define BLUETOOTH_HID_DEVICE__APPEARANCE 0x03C1
#define BLUETOOTH_HID_DEVICE__HID_SERVICE 0x1812
#define BLUETOOTH_HID_DEVICE__SEND_MS 1000
#define BLUETOOTH_HID_DEVICE__SEND_STEP_MS 10
#define BLUETOOTH_HID_DEVICE__NVS_NAMESPACE "bt_keyboard" /* Its old name: pairings stay. */
#define BLUETOOTH_HID_DEVICE__NVS_KEY "bonds"
#define BLUETOOTH_HID_DEVICE__BONDS CONFIG_BT_NIMBLE_MAX_BONDS
/* Both sides' keys per bond, and what each device subscribed to. */
#define BLUETOOTH_HID_DEVICE__RECORDS (2 * BLUETOOTH_HID_DEVICE__BONDS + CONFIG_BT_NIMBLE_MAX_CCCDS)
/* Each host subscribes to the four input reports and Service Changed. A full
 * store unpairs the oldest device, a keyboard Bruce connects to included. */
#define BLUETOOTH_HID_DEVICE__SUBSCRIPTIONS 5
_Static_assert(
    CONFIG_BT_NIMBLE_MAX_CCCDS >= BLUETOOTH_HID_DEVICE__BONDS * BLUETOOTH_HID_DEVICE__SUBSCRIPTIONS,
    "CONFIG_BT_NIMBLE_MAX_CCCDS too small for the paired hosts' subscriptions"
);

static const char *const TAG = "bt_hid_device";

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static bruce_process_id_t s_owner = BRUCE_PROCESS_ID_INVALID; /* The process that is the keyboard. */
static bruce_resource_id_t s_resource;
static volatile uint16_t s_connection = BLE_HS_CONN_HANDLE_NONE;
static volatile bool s_encrypted, s_subscribed, s_mouse_subscribed, s_gamepad_subscribed, s_consumer_subscribed;
static volatile bool s_forgetting; /* Pairings can't be taken from the radio while it advertises. */

/* ---- Services ------------------------------------------------------------ */

typedef struct {
    const void *data;
    uint16_t size;
} bluetooth_hid_device__value_t;

/* Report 1: modifiers, a reserved byte and six keys; the LEDs back. Report 2,
 * the mouse: buttons, x and y in 16 bits, and the wheel. Report 3, the gamepad: sticks,
 * triggers, D-pad and buttons, as an Xbox one has them over Bluetooth LE.
 * Report 4, media keys: one Consumer page usage. */
static const uint8_t s_report_map[] = {
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x06,       /* Usage (Keyboard) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x01,       /*   Report ID (1) */
    0x05, 0x07,       /*   Usage Page (Keyboard) */
    0x19, 0xE0,       /*   Usage Minimum (Left Ctrl) */
    0x29, 0xE7,       /*   Usage Maximum (Right GUI) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x25, 0x01,       /*   Logical Maximum (1) */
    0x75, 0x01,       /*   Report Size (1) */
    0x95, 0x08,       /*   Report Count (8) */
    0x81, 0x02,       /*   Input (Data, Variable, Absolute) */
    0x75, 0x08,       /*   Report Size (8) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x03,       /*   Input (Constant) */
    0x05, 0x08,       /*   Usage Page (LEDs) */
    0x19, 0x01,       /*   Usage Minimum (Num Lock) */
    0x29, 0x05,       /*   Usage Maximum (Kana) */
    0x75, 0x01,       /*   Report Size (1) */
    0x95, 0x05,       /*   Report Count (5) */
    0x91, 0x02,       /*   Output (Data, Variable, Absolute) */
    0x75, 0x03,       /*   Report Size (3) */
    0x95, 0x01,       /*   Report Count (1) */
    0x91, 0x03,       /*   Output (Constant) */
    0x05, 0x07,       /*   Usage Page (Keyboard) */
    0x19, 0x00,       /*   Usage Minimum (0) */
    0x2A, 0xFF, 0x00, /*   Usage Maximum (255) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x26, 0xFF, 0x00, /*   Logical Maximum (255) */
    0x75, 0x08,       /*   Report Size (8) */
    0x95, 0x06,       /*   Report Count (6) */
    0x81, 0x00,       /*   Input (Data, Array) */
    0xC0,             /* End Collection */
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x02,       /* Usage (Mouse) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x02,       /*   Report ID (2) */
    0x09, 0x01,       /*   Usage (Pointer) */
    0xA1, 0x00,       /*   Collection (Physical) */
    0x05, 0x09,       /*     Usage Page (Buttons) */
    0x19, 0x01,       /*     Usage Minimum (1) */
    0x29, 0x03,       /*     Usage Maximum (3) */
    0x15, 0x00,       /*     Logical Minimum (0) */
    0x25, 0x01,       /*     Logical Maximum (1) */
    0x75, 0x01,       /*     Report Size (1) */
    0x95, 0x03,       /*     Report Count (3) */
    0x81, 0x02,       /*     Input (Data, Variable, Absolute) */
    0x75, 0x05,       /*     Report Size (5) */
    0x95, 0x01,       /*     Report Count (1) */
    0x81, 0x03,       /*     Input (Constant) */
    0x05, 0x01,       /*     Usage Page (Generic Desktop) */
    0x09, 0x30,       /*     Usage (X) */
    0x09, 0x31,       /*     Usage (Y) */
    0x16, 0x01, 0x80, /*     Logical Minimum (-32767) */
    0x26, 0xFF, 0x7F, /*     Logical Maximum (32767) */
    0x75, 0x10,       /*     Report Size (16) */
    0x95, 0x02,       /*     Report Count (2) */
    0x81, 0x06,       /*     Input (Data, Variable, Relative) */
    0x09, 0x38,       /*     Usage (Wheel) */
    0x15, 0x81,       /*     Logical Minimum (-127) */
    0x25, 0x7F,       /*     Logical Maximum (127) */
    0x75, 0x08,       /*     Report Size (8) */
    0x95, 0x01,       /*     Report Count (1) */
    0x81, 0x06,       /*     Input (Data, Variable, Relative) */
    0xC0,             /*   End Collection */
    0xC0,             /* End Collection */
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x05,       /* Usage (Game Pad) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x03,       /*   Report ID (3) */
    0x09, 0x30,       /*   Usage (X) */
    0x09, 0x31,       /*   Usage (Y) */
    0x09, 0x32,       /*   Usage (Z): the right stick's x */
    0x09, 0x35,       /*   Usage (Rz): and y */
    0x15, 0x81,       /*   Logical Minimum (-127) */
    0x25, 0x7F,       /*   Logical Maximum (127) */
    0x75, 0x08,       /*   Report Size (8) */
    0x95, 0x04,       /*   Report Count (4) */
    0x81, 0x02,       /*   Input (Data, Variable, Absolute) */
    0x05, 0x02,       /*   Usage Page (Simulation Controls) */
    0x09, 0xC5,       /*   Usage (Brake): the left trigger */
    0x09, 0xC4,       /*   Usage (Accelerator): the right one */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x95, 0x02,       /*   Report Count (2) */
    0x81, 0x02,       /*   Input (Data, Variable, Absolute) */
    0x05, 0x01,       /*   Usage Page (Generic Desktop) */
    0x09, 0x39,       /*   Usage (Hat switch) */
    0x15, 0x01,       /*   Logical Minimum (1) */
    0x25, 0x08,       /*   Logical Maximum (8) */
    0x35, 0x00,       /*   Physical Minimum (0) */
    0x46, 0x3B, 0x01, /*   Physical Maximum (315) */
    0x65, 0x14,       /*   Unit (Degrees) */
    0x75, 0x04,       /*   Report Size (4) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x42,       /*   Input (Data, Variable, Absolute, Null State) */
    0x45, 0x00,       /*   Physical Maximum (0) */
    0x65, 0x00,       /*   Unit (None) */
    0x81, 0x03,       /*   Input (Constant) */
    0x05, 0x09,       /*   Usage Page (Buttons) */
    0x19, 0x01,       /*   Usage Minimum (1) */
    0x29, 0x0F,       /*   Usage Maximum (15) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x25, 0x01,       /*   Logical Maximum (1) */
    0x75, 0x01,       /*   Report Size (1) */
    0x95, 0x0F,       /*   Report Count (15) */
    0x81, 0x02,       /*   Input (Data, Variable, Absolute) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x03,       /*   Input (Constant) */
    0xC0,             /* End Collection */
    0x05, 0x0C,       /* Usage Page (Consumer) */
    0x09, 0x01,       /* Usage (Consumer Control) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, 0x04,       /*   Report ID (4) */
    0x19, 0x00,       /*   Usage Minimum (0) */
    0x2A, 0xFF, 0x03, /*   Usage Maximum (1023) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x26, 0xFF, 0x03, /*   Logical Maximum (1023) */
    0x75, 0x10,       /*   Report Size (16) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x00,       /*   Input (Data, Array) */
    0xC0,             /* End Collection */
};
static const uint8_t s_hid_information[] = {
    0x11, 0x01, 0x00, 0x03
}; /* HID 1.11; wakes the host, connectable. */
static const uint8_t s_report_protocol[] = {0x01};
static const uint8_t s_input_reference[] = {0x01, 0x01};   /* Report 1, input. */
static const uint8_t s_output_reference[] = {0x01, 0x02};  /* Report 1, output. */
static const uint8_t s_mouse_reference[] = {0x02, 0x01};   /* Report 2, input. */
static const uint8_t s_gamepad_reference[] = {0x03, 0x01}; /* Report 3, input. */
static const uint8_t s_consumer_reference[] = {0x04, 0x01}; /* Report 4, input. */
static const uint8_t s_pnp_id[] = {
    0x02, 0x3A, 0x30, 0x04, 0x40, 0x00, 0x01
}; /* USB 303A:4004, as over USB. */
static uint8_t s_input[8];
static uint8_t s_leds[1];
static uint8_t s_battery[1];
static uint8_t s_mouse[6];
static uint8_t s_gamepad[9];
static uint8_t s_consumer[2];
static uint16_t s_input_handle, s_mouse_handle, s_gamepad_handle, s_consumer_handle;

#define BLUETOOTH_HID_DEVICE__VALUE(array)                                                                     \
    (void *)&(const bluetooth_hid_device__value_t) { (array), sizeof(array) }

/* Reads give the value in `arg`. Writes (the LEDs, suspend, the protocol)
 * change nothing here. */
static int bluetooth_hid_device__access(
    uint16_t connection, uint16_t attribute, struct ble_gatt_access_ctxt *context, void *arg
) {
    (void)connection;
    (void)attribute;
    const bluetooth_hid_device__value_t *value = arg;
    if (context->op != BLE_GATT_ACCESS_OP_READ_CHR && context->op != BLE_GATT_ACCESS_OP_READ_DSC) return 0;
    return os_mbuf_append(context->om, value->data, value->size) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

#define BLUETOOTH_HID_DEVICE__CHR(id, array, chr_flags, ...)                                                   \
    {.uuid = BLE_UUID16_DECLARE(id),                                                                         \
     .access_cb = bluetooth_hid_device__access,                                                                \
     .arg = BLUETOOTH_HID_DEVICE__VALUE(array),                                                                \
     .flags = (chr_flags),                                                                                   \
     __VA_ARGS__}
#define BLUETOOTH_HID_DEVICE__REFERENCE(array)                                                                 \
    .descriptors = (struct ble_gatt_dsc_def[]) {                                                             \
        {.uuid = BLE_UUID16_DECLARE(0x2908),                                                                 \
         .att_flags = BLE_ATT_F_READ | BLE_ATT_F_READ_ENC,                                                   \
         .access_cb = bluetooth_hid_device__access,                                                            \
         .arg = BLUETOOTH_HID_DEVICE__VALUE(array)},                                                           \
            {0},                                                                                             \
    }
#define BLUETOOTH_HID_DEVICE__READ (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC)

/* Reading any of the HID service asks for encryption, which is what makes
 * a new device pair. */
static const struct ble_gatt_svc_def s_services[] = {
    {
     .type = BLE_GATT_SVC_TYPE_PRIMARY,
     .uuid = BLE_UUID16_DECLARE(0x180A), /* Device Information */
        .characteristics =
            (struct ble_gatt_chr_def[]){
                BLUETOOTH_HID_DEVICE__CHR(0x2A50, s_pnp_id, BLE_GATT_CHR_F_READ),
                {0},
            }, },
    {
     .type = BLE_GATT_SVC_TYPE_PRIMARY,
     .uuid = BLE_UUID16_DECLARE(0x180F), /* Battery */
        .characteristics =
            (struct ble_gatt_chr_def[]){
                BLUETOOTH_HID_DEVICE__CHR(0x2A19, s_battery, BLE_GATT_CHR_F_READ),
                {0},
            }, },
    {
     .type = BLE_GATT_SVC_TYPE_PRIMARY,
     .uuid = BLE_UUID16_DECLARE(BLUETOOTH_HID_DEVICE__HID_SERVICE),
     .characteristics =
            (struct ble_gatt_chr_def[]){
                BLUETOOTH_HID_DEVICE__CHR(0x2A4A, s_hid_information, BLUETOOTH_HID_DEVICE__READ),
                BLUETOOTH_HID_DEVICE__CHR(0x2A4B, s_report_map, BLUETOOTH_HID_DEVICE__READ),
                BLUETOOTH_HID_DEVICE__CHR(
                    0x2A4C, s_report_protocol, BLE_GATT_CHR_F_WRITE_NO_RSP
                ), /* Control point */
                BLUETOOTH_HID_DEVICE__CHR(
                    0x2A4E, s_report_protocol, BLUETOOTH_HID_DEVICE__READ | BLE_GATT_CHR_F_WRITE_NO_RSP
                ),
                BLUETOOTH_HID_DEVICE__CHR(
                    0x2A4D, s_input, BLUETOOTH_HID_DEVICE__READ | BLE_GATT_CHR_F_NOTIFY,
                    .val_handle = &s_input_handle, BLUETOOTH_HID_DEVICE__REFERENCE(s_input_reference)
                ),
                BLUETOOTH_HID_DEVICE__CHR(
                    0x2A4D, s_leds,
                    BLUETOOTH_HID_DEVICE__READ | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP |
                        BLE_GATT_CHR_F_WRITE_ENC,
                    BLUETOOTH_HID_DEVICE__REFERENCE(s_output_reference)
                ),
                /* Last: devices remember the attribute numbers of the ones above. */
                BLUETOOTH_HID_DEVICE__CHR(
                    0x2A4D, s_mouse, BLUETOOTH_HID_DEVICE__READ | BLE_GATT_CHR_F_NOTIFY,
                    .val_handle = &s_mouse_handle, BLUETOOTH_HID_DEVICE__REFERENCE(s_mouse_reference)
                ),
                BLUETOOTH_HID_DEVICE__CHR(
                    0x2A4D, s_gamepad, BLUETOOTH_HID_DEVICE__READ | BLE_GATT_CHR_F_NOTIFY,
                    .val_handle = &s_gamepad_handle, BLUETOOTH_HID_DEVICE__REFERENCE(s_gamepad_reference)
                ),
                BLUETOOTH_HID_DEVICE__CHR(
                    0x2A4D, s_consumer, BLUETOOTH_HID_DEVICE__READ | BLE_GATT_CHR_F_NOTIFY,
                    .val_handle = &s_consumer_handle, BLUETOOTH_HID_DEVICE__REFERENCE(s_consumer_reference)
                ),
                {0},
            }, },
    {0},
};

/* ---- Remembered pairings --------------------------------------------------- */

/* NimBLE keeps them in RAM (its own NVS copy is a sdkconfig option), so they
 * are copied to NVS here. */
typedef struct {
    int type;
    union ble_store_value value;
} bluetooth_hid_device__record_t;

typedef struct {
    size_t count;
    bluetooth_hid_device__record_t records[BLUETOOTH_HID_DEVICE__RECORDS];
} bluetooth_hid_device__records_t;

static const int s_record_types[] = {
    BLE_STORE_OBJ_TYPE_OUR_SEC, BLE_STORE_OBJ_TYPE_PEER_SEC, BLE_STORE_OBJ_TYPE_CCCD
};
#define BLUETOOTH_HID_DEVICE__RECORD_TYPES (sizeof(s_record_types) / sizeof(s_record_types[0]))

static struct ble_npl_event s_save_event;
static struct ble_npl_callout s_advertise_retry;
static bool s_retry_ready;
static void bluetooth_hid_device__retry(struct ble_npl_event *event);

static int bluetooth_hid_device__collect(int type, union ble_store_value *value, void *cookie) {
    bluetooth_hid_device__records_t *all = cookie;
    if (all->count == BLUETOOTH_HID_DEVICE__RECORDS) return 1;
    all->records[all->count++] = (bluetooth_hid_device__record_t){.type = type, .value = *value};
    return 0;
}

static void bluetooth_hid_device__save(struct ble_npl_event *event) {
    (void)event;
    bluetooth_hid_device__records_t *all = calloc(1, sizeof(*all));
    nvs_handle_t nvs;
    if (all == NULL || nvs_open(BLUETOOTH_HID_DEVICE__NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        free(all);
        ESP_LOGW(TAG, "pairings not saved");
        return;
    }
    for (size_t i = 0; i < BLUETOOTH_HID_DEVICE__RECORD_TYPES; ++i) {
        (void)ble_store_iterate(s_record_types[i], bluetooth_hid_device__collect, all);
    }
    esp_err_t err =
        all->count == 0
            ? nvs_erase_all(nvs)
            : nvs_set_blob(
                  nvs, BLUETOOTH_HID_DEVICE__NVS_KEY, all->records, all->count * sizeof(all->records[0])
              );
    if (err == ESP_OK) err = nvs_commit(nvs);
    if (err != ESP_OK) ESP_LOGW(TAG, "pairings not saved: %s", esp_err_to_name(err));
    nvs_close(nvs);
    free(all);
}

static void bluetooth_hid_device__load(void) {
    bluetooth_hid_device__records_t *all = calloc(1, sizeof(*all));
    nvs_handle_t nvs;
    if (all == NULL || nvs_open(BLUETOOTH_HID_DEVICE__NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
        free(all);
        return;
    }
    size_t size = sizeof(all->records);
    /* Another firmware's records can differ in size: pair again then. */
    if (nvs_get_blob(nvs, BLUETOOTH_HID_DEVICE__NVS_KEY, all->records, &size) == ESP_OK &&
        size % sizeof(all->records[0]) == 0) {
        ESP_LOGW(TAG, "%u saved pairing records", (unsigned)(size / sizeof(all->records[0])));
        for (size_t i = 0; i < size / sizeof(all->records[0]); ++i) {
            const union ble_store_value *value = &all->records[i].value;
            switch (all->records[i].type) {
                case BLE_STORE_OBJ_TYPE_OUR_SEC: (void)ble_store_write_our_sec(&value->sec); break;
                /* Also has the radio recognize a phone's changing address. */
                case BLE_STORE_OBJ_TYPE_PEER_SEC: (void)ble_store_write_peer_sec(&value->sec); break;
                case BLE_STORE_OBJ_TYPE_CCCD: (void)ble_store_write_cccd(&value->cccd); break;
                default: break;
            }
        }
    }
    nvs_close(nvs);
    free(all);
}

static void bluetooth_hid_device__changed(int type) {
    for (size_t i = 0; i < BLUETOOTH_HID_DEVICE__RECORD_TYPES; ++i) {
        /* Called under NimBLE's lock: the host task saves once it is out of it. */
        if (type == s_record_types[i]) ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_save_event);
    }
}

static int bluetooth_hid_device__store_write(int type, const union ble_store_value *value) {
    int rc = ble_store_config_write(type, value);
    if (rc == 0) bluetooth_hid_device__changed(type);
    return rc;
}

static int bluetooth_hid_device__store_delete(int type, const union ble_store_key *key) {
    int rc = ble_store_config_delete(type, key);
    if (rc == 0) bluetooth_hid_device__changed(type);
    return rc;
}

/* ---- The stack (bluetooth_nimble.c) ------------------------------------------ */

void bluetooth_hid_device__register(void) {
    ble_npl_event_init(&s_save_event, bluetooth_hid_device__save, NULL);
    s_retry_ready = ble_npl_callout_init(
        &s_advertise_retry, nimble_port_get_dflt_eventq(), bluetooth_hid_device__retry, NULL
    ) == 0;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr; /* A new pairing replaces the oldest. */
    ble_svc_gap_init();
    ble_svc_gatt_init();
    (void)ble_svc_gap_device_name_set(BRUCE_BLUETOOTH_HID_DEVICE_NAME);
    (void)ble_svc_gap_device_appearance_set(BLUETOOTH_HID_DEVICE__APPEARANCE);
    int rc = ble_gatts_count_cfg(s_services);
    if (rc == 0) rc = ble_gatts_add_svcs(s_services);
    if (rc != 0) ESP_LOGW(TAG, "services not added: %d", rc);
}

void bluetooth_hid_device__synced(void) {
    /* The host may have just emptied its store. NimBLE's own callbacks while
     * loading, so that it doesn't save again. */
    ble_hs_cfg.store_read_cb = ble_store_config_read;
    ble_hs_cfg.store_write_cb = ble_store_config_write;
    bluetooth_hid_device__load();
    ble_hs_cfg.store_write_cb = bluetooth_hid_device__store_write;
    ble_hs_cfg.store_delete_cb = bluetooth_hid_device__store_delete;
}

/* ---- Connection --------------------------------------------------------------- */

static bool bluetooth_hid_device__active(void) { return s_owner != BRUCE_PROCESS_ID_INVALID; }

static int bluetooth_hid_device__gap_event(struct ble_gap_event *event, void *arg);

static int bluetooth_hid_device__advertise(void) {
    static const ble_uuid16_t service = BLE_UUID16_INIT(BLUETOOTH_HID_DEVICE__HID_SERVICE);
    const struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .appearance = BLUETOOTH_HID_DEVICE__APPEARANCE,
        .appearance_is_present = 1,
        .uuids16 = &service,
        .num_uuids16 = 1,
        .uuids16_is_complete = 1,
        .name = (const uint8_t *)BRUCE_BLUETOOTH_HID_DEVICE_NAME,
        .name_len = sizeof(BRUCE_BLUETOOTH_HID_DEVICE_NAME) - 1,
        .name_is_complete = 1,
    };
    const struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = BLE_GAP_ADV_ITVL_MS(30),
        .itvl_max = BLE_GAP_ADV_ITVL_MS(50),
    };
    uint8_t own_address = BLE_OWN_ADDR_PUBLIC;
    (void)ble_hs_id_infer_auto(0, &own_address);
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc == 0)
        rc = ble_gap_adv_start(
            own_address, NULL, BLE_HS_FOREVER, &params, bluetooth_hid_device__gap_event, NULL
        );
    if (rc == BLE_HS_EALREADY) rc = 0;
    if (rc != 0) ESP_LOGW(TAG, "not advertising: %d", rc);
    return rc;
}

/* GAP may still be busy when a connection ends or the resolving list
 * changes. A failed restart otherwise leaves Input Bridge waiting silently. */
static void bluetooth_hid_device__retry(struct ble_npl_event *event) {
    (void)event;
    if (!bluetooth_hid_device__active() || s_forgetting ||
        s_connection != BLE_HS_CONN_HANDLE_NONE || ble_gap_adv_active()) return;
    if (bluetooth_hid_device__advertise() && s_retry_ready)
        (void)ble_npl_callout_reset(&s_advertise_retry, ble_npl_time_ms_to_ticks32(500));
}

/* For the log (warnings: info is compiled out): who connected, and whether
 * Bruce still has its key. */
static void bluetooth_hid_device__log_peer(uint16_t connection) {
    struct ble_gap_conn_desc peer;
    if (ble_gap_conn_find(connection, &peer) != 0) return;
    struct ble_store_key_sec key = {.peer_addr = peer.peer_id_addr};
    struct ble_store_value_sec value;
    const uint8_t *a = peer.peer_id_addr.val; /* Stored backwards. */
    ESP_LOGW(
        TAG, "%02X:%02X:%02X:%02X:%02X:%02X connected, %s", a[5], a[4], a[3], a[2], a[1], a[0],
        ble_store_read_our_sec(&key, &value) == 0 ? "Bruce has its key" : "Bruce has no key for it"
    );
}

static int bluetooth_hid_device__gap_event(struct ble_gap_event *event, void *arg) {
    (void)arg;
    struct ble_gap_conn_desc peer;
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0) {
                s_encrypted = s_subscribed = s_mouse_subscribed = s_gamepad_subscribed = s_consumer_subscribed = false;
                s_connection = event->connect.conn_handle;
                bluetooth_hid_device__log_peer(s_connection);
                /* Stopped while it was connecting. */
                if (!bluetooth_hid_device__active())
                    (void)ble_gap_terminate(s_connection, BLE_ERR_REM_USER_CONN_TERM);
                else (void)ble_gap_security_initiate(s_connection);
                break;
            }
            /* fall through */
        case BLE_GAP_EVENT_DISCONNECT:
            if (event->type == BLE_GAP_EVENT_DISCONNECT)
                ESP_LOGW(TAG, "disconnected: 0x%x", event->disconnect.reason);
            s_connection = BLE_HS_CONN_HANDLE_NONE;
            s_encrypted = s_subscribed = s_mouse_subscribed = s_gamepad_subscribed = s_consumer_subscribed = false;
            /* fall through */
        case BLE_GAP_EVENT_ADV_COMPLETE:
            bluetooth_hid_device__retry(NULL);
            break;
        case BLE_GAP_EVENT_ENC_CHANGE:
            s_encrypted = event->enc_change.status == 0;
            if (!s_encrypted) {
                int status = event->enc_change.status;
                ESP_LOGW(
                    TAG, "pairing failed: %d%s", status,
                    status == BLE_HS_HCI_ERR(BLE_ERR_PINKEY_MISSING) ? " (Bruce has no key for it)" : ""
                );
            } else {
                if (ble_gap_conn_find(event->enc_change.conn_handle, &peer) == 0)
                    ESP_LOGW(TAG, "encrypted, %s", peer.sec_state.bonded ? "paired" : "not paired");
                /* A report every 15 ms: many hosts start out too slow for a mouse. */
                static const struct ble_gap_upd_params fast = {
                    .itvl_min = BLE_GAP_CONN_ITVL_MS(15),
                    .itvl_max = BLE_GAP_CONN_ITVL_MS(15),
                    .supervision_timeout = 400,
                };
                (void)ble_gap_update_params(event->enc_change.conn_handle, &fast);
            }
            break;
        case BLE_GAP_EVENT_SUBSCRIBE:
            if (event->subscribe.attr_handle == s_input_handle) s_subscribed = event->subscribe.cur_notify;
            if (event->subscribe.attr_handle == s_mouse_handle)
                s_mouse_subscribed = event->subscribe.cur_notify;
            if (event->subscribe.attr_handle == s_gamepad_handle)
                s_gamepad_subscribed = event->subscribe.cur_notify;
            if (event->subscribe.attr_handle == s_consumer_handle)
                s_consumer_subscribed = event->subscribe.cur_notify;
            break;
        case BLE_GAP_EVENT_REPEAT_PAIRING:
            if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &peer) != 0) {
                return BLE_GAP_REPEAT_PAIRING_IGNORE;
            }
            /* Encrypted with the saved key, it still has it: forgetting it here
             * would leave the device with a key Bruce no longer knows when
             * the new pairing fails. */
            if (peer.sec_state.encrypted) {
                ESP_LOGW(TAG, "the device asked to pair again: kept the pairing");
                return BLE_GAP_REPEAT_PAIRING_IGNORE;
            }
            /* It forgot the pairing and Bruce didn't: start over. */
            ESP_LOGW(TAG, "the device lost its key: pairing again");
            (void)ble_store_util_delete_peer(&peer.peer_id_addr);
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        default: break;
    }
    return 0;
}

/* ---- API ---------------------------------------------------------------------- */

bool bluetooth_hid_device__is_supported(void) { return true; }

/* Also runs when the owner ends without stopping. */
static void bluetooth_hid_device__close(void *context) {
    (void)context;
    portENTER_CRITICAL(&s_mux);
    s_owner = BRUCE_PROCESS_ID_INVALID;
    portEXIT_CRITICAL(&s_mux);
    if (s_retry_ready) ble_npl_callout_stop(&s_advertise_retry);
    (void)ble_gap_adv_stop();
    uint16_t connection = s_connection;
    if (connection != BLE_HS_CONN_HANDLE_NONE)
        (void)ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
}

bruce_result_t bluetooth_hid_device__start(void) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_BT);
    if (result == BRUCE_OK) result = bluetooth__stack_init();
    if (result != BRUCE_OK) return result;
    bruce_process_id_t self = process__current_id();
    if (self == BRUCE_PROCESS_ID_INVALID) return BRUCE_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_mux);
    bruce_process_id_t owner = s_owner;
    if (owner == BRUCE_PROCESS_ID_INVALID) s_owner = self;
    portEXIT_CRITICAL(&s_mux);
    if (owner != BRUCE_PROCESS_ID_INVALID) return owner == self ? BRUCE_OK : BRUCE_ERR_BUSY;

    int battery = device__get_battery();
    s_battery[0] = battery >= 0 && battery <= 100 ? (uint8_t)battery : 100;
    memset(s_input, 0, sizeof(s_input));
    s_resource = process_registry__resource_register(bluetooth_hid_device__close, NULL);
    if (s_resource == BRUCE_RESOURCE_ID_INVALID) {
        bluetooth_hid_device__close(NULL);
        return BRUCE_ERR_RESOURCE_LIMIT;
    }
    /* Still disconnecting from the last time: it advertises once that is done. */
    if (s_connection == BLE_HS_CONN_HANDLE_NONE && bluetooth_hid_device__advertise() != 0) {
        bluetooth_hid_device__stop();
        return BRUCE_ERR_IO;
    }
    return BRUCE_OK;
}

void bluetooth_hid_device__stop(void) {
    if (!bluetooth_hid_device__active() || s_owner != process__current_id()) return;
    (void)process_registry__resource_release(s_resource);
    bluetooth_hid_device__close(NULL);
}

bool bluetooth_hid_device__connected(void) {
    return bluetooth_hid_device__active() && s_connection != BLE_HS_CONN_HANDLE_NONE && s_encrypted &&
           s_subscribed;
}

static bruce_result_t bluetooth_hid_device__send(uint16_t handle, const void *report, uint16_t size) {
    /* Typing faster than the radio sends runs out of buffers for a moment. */
    for (int waited = 0; waited < BLUETOOTH_HID_DEVICE__SEND_MS; waited += BLUETOOTH_HID_DEVICE__SEND_STEP_MS) {
        struct os_mbuf *buffer = ble_hs_mbuf_from_flat(report, size);
        int rc = buffer == NULL ? BLE_HS_ENOMEM : ble_gatts_notify_custom(s_connection, handle, buffer);
        if (rc == 0) return BRUCE_OK;
        if (!bluetooth_hid_device__connected()) return BRUCE_ERR_NOT_FOUND;
        if (rc != BLE_HS_ENOMEM && rc != BLE_HS_EBUSY) return BRUCE_ERR_IO;
        vTaskDelay(pdMS_TO_TICKS(BLUETOOTH_HID_DEVICE__SEND_STEP_MS));
    }
    return BRUCE_ERR_TIMEOUT;
}

static bruce_result_t bluetooth_hid_device__may_send(void) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_BT);
    if (permission != BRUCE_OK) return permission;
    if (!bluetooth_hid_device__connected()) return BRUCE_ERR_NOT_FOUND;
    return s_owner == process__current_id() ? BRUCE_OK : BRUCE_ERR_BUSY;
}

bruce_result_t bluetooth_hid_device__keyboard(uint8_t modifiers, const uint8_t keys[6]) {
    bruce_result_t result = bluetooth_hid_device__may_send();
    if (result != BRUCE_OK) return result;
    s_input[0] = modifiers;
    if (keys != NULL) memcpy(&s_input[2], keys, 6);
    else memset(&s_input[2], 0, 6);
    return bluetooth_hid_device__send(s_input_handle, s_input, sizeof(s_input));
}

static int bluetooth_hid_device__clamp(int value, int limit) {
    return value < -limit ? -limit : value > limit ? limit : value;
}

bruce_result_t bluetooth_hid_device__mouse(uint8_t buttons, int dx, int dy, int wheel) {
    bruce_result_t result = bluetooth_hid_device__may_send();
    if (result != BRUCE_OK) return result;
    if (!s_mouse_subscribed) return BRUCE_ERR_UNSUPPORTED;
    uint16_t x = (uint16_t)bluetooth_hid_device__clamp(dx, INT16_MAX);
    uint16_t y = (uint16_t)bluetooth_hid_device__clamp(dy, INT16_MAX);
    const uint8_t report[sizeof(s_mouse)] = {
        buttons & 0x07,
        (uint8_t)x,
        (uint8_t)(x >> 8),
        (uint8_t)y,
        (uint8_t)(y >> 8),
        (uint8_t)bluetooth_hid_device__clamp(wheel, INT8_MAX),
    };
    return bluetooth_hid_device__send(s_mouse_handle, report, sizeof(report));
}

bruce_result_t bluetooth_hid_device__gamepad(const hid__gamepad_t *state) {
    bruce_result_t result = bluetooth_hid_device__may_send();
    if (result != BRUCE_OK) return result;
    if (!s_gamepad_subscribed) return BRUCE_ERR_UNSUPPORTED;
    static const hid__gamepad_t released;
    if (state == NULL) state = &released;
    /* Where Android and Linux look for each of state->buttons; their 6th is unused. */
    static const uint8_t places[] = {0, 1, 2, 3, 4, 6, 7, 8, 9, 11, 10, 13, 14, 12};
    uint16_t buttons = 0;
    for (size_t i = 0; i < sizeof(places); ++i) {
        if (state->buttons & (1u << i)) buttons |= (uint16_t)(1u << places[i]);
    }
    /* By the four directions' bits; opposite ones cancel out. */
    static const uint8_t hats[16] = {0, 1, 3, 2, 5, 0, 4, 3, 7, 8, 0, 1, 6, 7, 5, 0};
    const uint8_t report[sizeof(s_gamepad)] = {
        (uint8_t)state->axes[0],
        (uint8_t)state->axes[1],
        (uint8_t)state->axes[2],
        (uint8_t)state->axes[3],
        state->triggers[0] & 0x7F,
        state->triggers[1] & 0x7F,
        hats[state->dpad & 0x0F],
        (uint8_t)buttons,
        (uint8_t)(buttons >> 8),
    };
    return bluetooth_hid_device__send(s_gamepad_handle, report, sizeof(report));
}

bruce_result_t bluetooth_hid_device__consumer(uint16_t usage) {
    bruce_result_t result = bluetooth_hid_device__may_send();
    if (result != BRUCE_OK) return result;
    if (!s_consumer_subscribed) return BRUCE_ERR_UNSUPPORTED;
    const uint8_t report[sizeof(s_consumer)] = {(uint8_t)usage, (uint8_t)(usage >> 8)};
    return bluetooth_hid_device__send(s_consumer_handle, report, sizeof(report));
}

bruce_result_t bluetooth_hid_device__forget(void) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_BT);
    if (permission != BRUCE_OK) return permission;
    if (!bluetooth_hid_device__active() || s_owner != process__current_id()) return BRUCE_ERR_INVALID_STATE;
    ble_addr_t peers[BLUETOOTH_HID_DEVICE__BONDS];
    int count = 0;
    s_forgetting = true;
    (void)ble_gap_adv_stop();
    int rc = ble_store_util_bonded_peers(peers, &count, BLUETOOTH_HID_DEVICE__BONDS);
    for (int i = 0; rc == 0 && i < count; ++i) rc = ble_gap_unpair(&peers[i]);
    s_forgetting = false;
    /* Otherwise it advertises once the connected device is gone. */
    bluetooth_hid_device__retry(NULL);
    return rc == 0 ? BRUCE_OK : rc == BLE_HS_EBUSY ? BRUCE_ERR_BUSY : BRUCE_ERR_IO;
}

#else

void bluetooth_hid_device__register(void) {}
void bluetooth_hid_device__synced(void) {}
bool bluetooth_hid_device__is_supported(void) { return false; }
bruce_result_t bluetooth_hid_device__start(void) { return BRUCE_ERR_UNSUPPORTED; }
void bluetooth_hid_device__stop(void) {}
bool bluetooth_hid_device__connected(void) { return false; }

bruce_result_t bluetooth_hid_device__keyboard(uint8_t modifiers, const uint8_t keys[6]) {
    (void)modifiers;
    (void)keys;
    return BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t bluetooth_hid_device__mouse(uint8_t buttons, int dx, int dy, int wheel) {
    (void)buttons;
    (void)dx;
    (void)dy;
    (void)wheel;
    return BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t bluetooth_hid_device__gamepad(const hid__gamepad_t *state) {
    (void)state;
    return BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t bluetooth_hid_device__consumer(uint16_t usage) {
    (void)usage;
    return BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t bluetooth_hid_device__forget(void) { return BRUCE_ERR_UNSUPPORTED; }

#endif
