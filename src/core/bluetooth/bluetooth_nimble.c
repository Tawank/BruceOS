/* NimBLE backend for BLE advertisement scanning. Compiled in only when
 * CONFIG_BT_NIMBLE_ENABLED is on (see src/CMakeLists.txt) -- every BLE-only
 * target (no Classic Bluetooth radio, so no use for Bluedroid's dual-mode
 * footprint). See bluetooth_bluedroid.c for the Bluedroid backend used on
 * targets that also need Classic Bluetooth HID host support (bluetooth_hid_host.c).
 * Both implement the exact same bluetooth__stack_init()/bluetooth__scan_ble()
 * contract declared in bluetooth_internal.h / core_sdk/bluetooth.h, so
 * bluetooth.c's facade and every caller of bluetooth__scan_ble() are
 * backend-agnostic.
 *
 * Modeled directly on ESP-IDF's own "blecent" example (the stock BLE
 * central/scan reference) -- see examples/bluetooth/nimble/blecent in the
 * ESP-IDF tree this was built against. */

#include <stdlib.h>
#include <string.h>

#include "core/bluetooth/bluetooth_internal.h"
#include "core_sdk/bluetooth.h"
#include "core_sdk/permission.h"

#include "esp_bt.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#if CONFIG_ESP_HOSTED_ENABLE_BT_NIMBLE
#include "esp_hosted.h"
#include "hal/hal.h"
#endif

#define BLUETOOTH__SYNC_DONE_BIT BIT0
#define BLUETOOTH__SCAN_DONE_BIT BIT1
#define BLUETOOTH__SYNC_TIMEOUT_MS 5000
#define BLUETOOTH__DEFAULT_SCAN_MS 5000
#define BLUETOOTH__MAX_SCAN_MS 30000
#define BLUETOOTH__MAX_RESULTS 64

static const char *const TAG = "bruce_bt";
static StaticSemaphore_t s_mutex_storage;
static SemaphoreHandle_t s_mutex;
static EventGroupHandle_t s_events;
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_initialized;
static uint8_t s_own_addr_type;
static bool s_scanning;
static bool s_advertising;

/* Only one scan can be in flight on the radio; concurrent
 * bluetooth__scan_start() callers join the same round rather than
 * restarting it. s_scan_refcount is how many haven't collected it yet;
 * s_scan_cache is that round's results, filled live as advertisements
 * arrive (see bluetooth__collect_scan_result()) and shared out (guarded by
 * s_mutex) once BLUETOOTH__SCAN_DONE_BIT is set. */
static int s_scan_refcount;
static bluetooth__device_t *s_scan_cache; /* Allocated for a round, freed once every waiter has it. */
static size_t s_scan_cache_count;

static void bluetooth__lock(void) {
    if (s_mutex == NULL) {
        portENTER_CRITICAL(&s_init_mux);
        if (s_mutex == NULL) s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_storage);
        portEXIT_CRITICAL(&s_init_mux);
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
}

static void bluetooth__unlock(void) { xSemaphoreGive(s_mutex); }

static void bluetooth__copy_name(
    char *destination, size_t destination_size, const uint8_t *source, size_t source_length
) {
    if (destination == NULL || destination_size == 0) return;
    size_t length = source_length < destination_size - 1 ? source_length : destination_size - 1;
    if (source != NULL && length > 0) memcpy(destination, source, length);
    destination[length] = '\0';
}

/* NimBLE stores ble_addr_t.val[] in on-air (little-endian) order -- reversed
 * from the left-to-right MAC order every caller of bluetooth__scan_ble()
 * expects (and that the Bluedroid backend already produces directly from
 * esp_bd_addr_t). Reverse on the way in so both backends hand out identical
 * address bytes. */
static void bluetooth__copy_address(uint8_t destination[BRUCE_BLUETOOTH_ADDRESS_LEN], const ble_addr_t *source) {
    for (size_t i = 0; i < BRUCE_BLUETOOTH_ADDRESS_LEN; ++i) {
        destination[i] = source->val[BRUCE_BLUETOOTH_ADDRESS_LEN - 1 - i];
    }
}

/* In PSRAM when there is some. */
static bool bluetooth__cache_alloc_locked(void) {
    if (s_scan_cache == NULL) {
        s_scan_cache = heap_caps_calloc_prefer(
            BLUETOOTH__MAX_RESULTS, sizeof(*s_scan_cache), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT
        );
    }
    return s_scan_cache != NULL;
}

static void bluetooth__cache_free_locked(void) {
    heap_caps_free(s_scan_cache);
    s_scan_cache = NULL;
    s_scan_cache_count = 0;
}

static void bluetooth__collect_scan_result(const struct ble_gap_disc_desc *result) {
    bluetooth__lock();
    if (!s_scanning || s_scan_cache == NULL) {
        bluetooth__unlock();
        return;
    }

    uint8_t address[BRUCE_BLUETOOTH_ADDRESS_LEN];
    bluetooth__copy_address(address, &result->addr);
    /* Controller-resolved identities use types 2/3. The bond store and
     * public SDK use the equivalent public/random types 0/1. */
    uint8_t type = result->addr.type;
    if (type == BLE_ADDR_PUBLIC_ID) type = BLE_ADDR_PUBLIC;
    if (type == BLE_ADDR_RANDOM_ID) type = BLE_ADDR_RANDOM;

    size_t index = s_scan_cache_count;
    for (size_t i = 0; i < s_scan_cache_count; ++i) {
        if (s_scan_cache[i].address_type == type &&
            memcmp(s_scan_cache[i].address, address, sizeof(address)) == 0) {
            index = i;
            break;
        }
    }
    if (index == s_scan_cache_count) {
        if (s_scan_cache_count >= BLUETOOTH__MAX_RESULTS) {
            bluetooth__unlock();
            return;
        }
        memset(&s_scan_cache[index], 0, sizeof(s_scan_cache[index]));
        memcpy(s_scan_cache[index].address, address, sizeof(address));
        s_scan_cache_count++;
    }

    bluetooth__device_t *device = &s_scan_cache[index];
    device->address_type = type;
    device->rssi = result->rssi;

    struct ble_hs_adv_fields fields;
    if (ble_hs_adv_parse_fields(&fields, result->data, result->length_data) == 0 && fields.name != NULL) {
        bluetooth__copy_name(device->name, sizeof(device->name), fields.name, fields.name_len);
    }
    bluetooth__unlock();
}

static int bluetooth__gap_event(struct ble_gap_event *event, void *argument) {
    (void)argument;
    switch (event->type) {
        case BLE_GAP_EVENT_DISC: bluetooth__collect_scan_result(&event->disc); break;
        case BLE_GAP_EVENT_DISC_COMPLETE:
            bluetooth__lock();
            s_scanning = false;
            bluetooth__unlock();
            if (s_events != NULL) xEventGroupSetBits(s_events, BLUETOOTH__SCAN_DONE_BIT);
            break;
        default: break;
    }
    return 0;
}

static void bluetooth__on_reset(int reason) { ESP_LOGW(TAG, "NimBLE host reset, reason %d", reason); }

static void bluetooth__on_sync(void) {
    int error = ble_hs_util_ensure_addr(0);
    if (error != 0) ESP_LOGW(TAG, "no usable BLE identity address: %d", error);
    if (ble_hs_id_infer_auto(0, &s_own_addr_type) != 0) s_own_addr_type = BLE_OWN_ADDR_PUBLIC;
    bluetooth_hid_device__synced();
    if (s_events != NULL) xEventGroupSetBits(s_events, BLUETOOTH__SYNC_DONE_BIT);
}

static void bluetooth__host_task(void *parameter) {
    (void)parameter;
    /* Returns only once nimble_port_stop() is called, which Bruce never does
     * -- the host runs for the lifetime of the process. */
    nimble_port_run();
    nimble_port_freertos_deinit();
}

bruce_result_t bluetooth__stack_init(void) {
    bluetooth__lock();
    if (s_initialized) {
        bluetooth__unlock();
        return BRUCE_OK;
    }

    esp_err_t error = nvs_flash_init();
    if (error == ESP_ERR_NVS_NO_FREE_PAGES || error == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        error = nvs_flash_erase();
        if (error == ESP_OK) error = nvs_flash_init();
    }
    if (error != ESP_OK) {
        bluetooth__unlock();
        return BRUCE_ERR_IO;
    }

    s_events = xEventGroupCreate();
    if (s_events == NULL) {
        bluetooth__unlock();
        return BRUCE_ERR_NO_MEMORY;
    }

#if CONFIG_ESP_HOSTED_ENABLE_BT_NIMBLE
    /* The controller is the coprocessor's, reached over ESP-Hosted's VHCI
     * (hal/drivers/coprocessor/hosted.h). Held for good: Bluetooth is not
     * shut down once started. */
    const hal_device_t *coprocessor = hal_device_find("coprocessor");
    if (hal_device_get(coprocessor) != BRUCE_OK) {
        ESP_LOGE(TAG, "no coprocessor for Bluetooth");
        bluetooth__unlock();
        return BRUCE_ERR_IO;
    }
    if (esp_hosted_bt_controller_init() != ESP_OK || esp_hosted_bt_controller_enable() != ESP_OK) {
        ESP_LOGE(TAG, "coprocessor Bluetooth controller did not start");
        hal_device_put(coprocessor);
        bluetooth__unlock();
        return BRUCE_ERR_IO;
    }
#endif
    error = nimble_port_init();
    if (error != ESP_OK) {
        ESP_LOGE(TAG, "NimBLE port init failed: %s", esp_err_to_name(error));
        bluetooth__unlock();
        return BRUCE_ERR_IO;
    }

    ble_hs_cfg.reset_cb = bluetooth__on_reset;
    ble_hs_cfg.sync_cb = bluetooth__on_sync;
    bluetooth_hid_device__register();
    bluetooth_gatt__init();

    nimble_port_freertos_init(bluetooth__host_task);

    EventBits_t bits = xEventGroupWaitBits(
        s_events, BLUETOOTH__SYNC_DONE_BIT, pdTRUE, pdFALSE, pdMS_TO_TICKS(BLUETOOTH__SYNC_TIMEOUT_MS)
    );
    if ((bits & BLUETOOTH__SYNC_DONE_BIT) == 0) {
        ESP_LOGE(TAG, "NimBLE host/controller sync timed out");
        bluetooth__unlock();
        return BRUCE_ERR_TIMEOUT;
    }

    s_initialized = true;
    bluetooth__unlock();
    return BRUCE_OK;
}

static int bluetooth__compare_rssi(const void *left, const void *right) {
    const bluetooth__device_t *a = left;
    const bluetooth__device_t *b = right;
    return (int)b->rssi - (int)a->rssi;
}

bruce_result_t bluetooth__scan_start(uint32_t timeout_ms) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_BT);
    if (permission != BRUCE_OK) return permission;
    if (timeout_ms == 0) timeout_ms = BLUETOOTH__DEFAULT_SCAN_MS;
    if (timeout_ms > BLUETOOTH__MAX_SCAN_MS) return BRUCE_ERR_INVALID_ARGUMENT;

    bruce_result_t initialized = bluetooth__stack_init();
    if (initialized != BRUCE_OK) return initialized;

    bluetooth__lock();
    if (s_scan_refcount == 0) {
        /* Fresh round: only clear the bit here, never in
         * bluetooth__scan_poll(), so multiple waiters can safely observe
         * the same completion. */
        if (!bluetooth__cache_alloc_locked()) {
            bluetooth__unlock();
            return BRUCE_ERR_NO_MEMORY;
        }
        xEventGroupClearBits(s_events, BLUETOOTH__SCAN_DONE_BIT);
        s_scan_cache_count = 0;
        s_scanning = true;

        struct ble_gap_disc_params parameters = {
            .itvl = 0x50,
            .window = 0x30,
            .filter_policy = BLE_HCI_SCAN_FILT_NO_WL,
            .limited = 0,
            .passive = 0,
            .filter_duplicates = 0,
        };
        /* Non-blocking: ble_gap_disc() kicks the scan off on NimBLE's own
         * host task and returns immediately, reporting each advertisement
         * (and eventual completion) through bluetooth__gap_event() -- we
         * don't sit here holding s_mutex for the whole scan. */
        int error = ble_gap_disc(s_own_addr_type, (int32_t)timeout_ms, &parameters, bluetooth__gap_event, NULL);
        if (error != 0) {
            s_scanning = false;
            bluetooth__cache_free_locked();
            bluetooth__unlock();
            return error == BLE_HS_EBUSY ? BRUCE_ERR_BUSY : BRUCE_ERR_IO;
        }
    } /* else: a round is already in flight or uncollected -- join it instead
       * of restarting the radio scan out from under that caller. */
    s_scan_refcount++;
    bluetooth__unlock();
    return BRUCE_OK;
}

int bluetooth__scan_poll(bluetooth__device_t *devices, size_t capacity, uint32_t timeout_ms) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_BT);
    if (permission != BRUCE_OK) return (int)permission;
    if (capacity != 0 && devices == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (s_events == NULL) return BRUCE_ERR_IO;

    /* pdFALSE clear-on-exit: FreeRTOS doesn't reliably wake multiple tasks
     * blocked on the same auto-clearing bit, so this stays level-triggered
     * until bluetooth__scan_start() clears it for the next round. A timeout
     * here leaves the round untouched -- call again to keep waiting. */
    EventBits_t bits = xEventGroupWaitBits(
        s_events, BLUETOOTH__SCAN_DONE_BIT, pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms)
    );
    if ((bits & BLUETOOTH__SCAN_DONE_BIT) == 0) { return BRUCE_ERR_TIMEOUT; }

    bluetooth__lock();
    if (s_scan_cache_count > 1) qsort(s_scan_cache, s_scan_cache_count, sizeof(*s_scan_cache), bluetooth__compare_rssi);
    int count = (int)s_scan_cache_count;
    if (devices != NULL) {
        size_t to_copy = (size_t)count < capacity ? (size_t)count : capacity;
        for (size_t i = 0; i < to_copy; ++i) { devices[i] = s_scan_cache[i]; }
        count = (int)to_copy;
    } else {
        count = 0; /* caller didn't want records (capacity 0 / devices NULL) */
    }
    if (s_scan_refcount > 0) s_scan_refcount--;
    if (s_scan_refcount == 0) {
        s_scanning = false;
        bluetooth__cache_free_locked();
    }
    bluetooth__unlock();
    return count;
}

bruce_result_t bluetooth__scan_cancel(void) {
    if (s_events == NULL) return BRUCE_OK;
    bluetooth__lock();
    if (s_scan_refcount > 0) s_scan_refcount--;
    bool last_waiter = s_scan_refcount == 0;
    bool was_scanning = s_scanning;
    if (last_waiter) {
        s_scanning = false;
        bluetooth__cache_free_locked();
    }
    bluetooth__unlock();
    if (!last_waiter) return BRUCE_OK; /* someone else is still waiting on this round */
    if (!was_scanning) return BRUCE_OK; /* already finished on its own */
    return ble_gap_disc_cancel() == 0 ? BRUCE_OK : BRUCE_ERR_IO; /* best-effort */
}

int bluetooth__scan_ble(bluetooth__device_t *devices, size_t capacity, uint32_t timeout_ms) {
    if (timeout_ms == 0) timeout_ms = BLUETOOTH__DEFAULT_SCAN_MS;
    bruce_result_t start = bluetooth__scan_start(timeout_ms);
    if (start != BRUCE_OK) return (int)start;
    int result = bluetooth__scan_poll(devices, capacity, timeout_ms + 1500);
    if (result == BRUCE_ERR_TIMEOUT) { (void)bluetooth__scan_cancel(); }
    return result;
}

/* A central may connect to a connectable spam advert; no service backs it, so
 * drop it right away to free the slot and let the next round keep advertising. */
static int bluetooth__adv_event(struct ble_gap_event *event, void *argument) {
    (void)argument;
    if (event->type == BLE_GAP_EVENT_CONNECT && event->connect.status == 0) {
        (void)ble_gap_terminate(event->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
    return 0;
}

bruce_result_t bluetooth__advertise_raw(
    const uint8_t address[BRUCE_BLUETOOTH_ADDRESS_LEN], const void *adv_data, size_t adv_len, bool connectable
) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_BT);
    if (permission != BRUCE_OK) return permission;
    if (address == NULL || (adv_len != 0 && adv_data == NULL) || adv_len > BRUCE_BLUETOOTH_ADV_DATA_MAX) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    bruce_result_t initialized = bluetooth__stack_init();
    if (initialized != BRUCE_OK) return initialized;

    /* NimBLE wants the address on-air (little-endian), reversed from the
     * display MAC order callers pass -- the mirror of bluetooth__copy_address()
     * above. A static random address needs its two most-significant bits set,
     * i.e. the top bits of the last on-air byte. */
    uint8_t rnd[BRUCE_BLUETOOTH_ADDRESS_LEN];
    for (size_t i = 0; i < BRUCE_BLUETOOTH_ADDRESS_LEN; ++i) {
        rnd[i] = address[BRUCE_BLUETOOTH_ADDRESS_LEN - 1 - i];
    }
    rnd[BRUCE_BLUETOOTH_ADDRESS_LEN - 1] |= 0xC0;

    bluetooth__lock();
    /* Stop whatever is advertising first (our own previous identity, or the
     * HID keyboard's advert) so the single legacy advertising instance is
     * free to reconfigure. */
    (void)ble_gap_adv_stop();
    s_advertising = false;
    int rc = ble_hs_id_set_rnd(rnd);
    if (rc == 0) rc = ble_gap_adv_set_data(adv_data, (int)adv_len);
    if (rc == 0) {
        struct ble_gap_adv_params params = {
            .conn_mode = connectable ? BLE_GAP_CONN_MODE_UND : BLE_GAP_CONN_MODE_NON,
            .disc_mode = BLE_GAP_DISC_MODE_GEN,
        };
        rc = ble_gap_adv_start(
            BLE_OWN_ADDR_RANDOM, NULL, BLE_HS_FOREVER, &params, bluetooth__adv_event, NULL
        );
    }
    if (rc == 0) s_advertising = true;
    bluetooth__unlock();
    return rc == 0 ? BRUCE_OK : BRUCE_ERR_IO;
}

bruce_result_t bluetooth__advertise_stop(void) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_BT);
    if (permission != BRUCE_OK) return permission;
    if (s_mutex == NULL || !s_initialized) return BRUCE_OK;
    bluetooth__lock();
    if (s_advertising) {
        (void)ble_gap_adv_stop();
        s_advertising = false;
    }
    bluetooth__unlock();
    return BRUCE_OK;
}

bruce_result_t bluetooth__set_adv_tx_power(bruce_bluetooth_tx_power_t level) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_BT);
    if (permission != BRUCE_OK) return permission;
    esp_power_level_t esp_level;
    switch (level) {
        case BRUCE_BLUETOOTH_TX_POWER_LOW: esp_level = ESP_PWR_LVL_N0; break;
        case BRUCE_BLUETOOTH_TX_POWER_MEDIUM: esp_level = ESP_PWR_LVL_P3; break;
        case BRUCE_BLUETOOTH_TX_POWER_HIGH: esp_level = ESP_PWR_LVL_P6; break;
        case BRUCE_BLUETOOTH_TX_POWER_MAX:
        default: esp_level = ESP_PWR_LVL_P9; break;
    }
    return esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, esp_level) == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
}
