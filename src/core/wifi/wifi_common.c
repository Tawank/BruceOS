#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/config/config.h"
#include "core/clock/clock.h"
#include "core/network/network.h"
#include "core/wifi/wifi_common.h"
#include "core_sdk/config.h"
#include "core_sdk/permission.h"
#include "core_sdk/status_icon.h"
#include "core_sdk/wifi.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/hal.h"
#include "lwip/inet.h"
#include "nvs_flash.h"

#define WIFI__CONNECTED_BIT BIT0
#define WIFI__AP_BIT BIT1
#define WIFI__SCAN_DONE_BIT BIT2
#define WIFI__DEFAULT_CONNECT_TIMEOUT_MS 10000
#define WIFI__SCAN_TIMEOUT_MS 10000
/* Caps how many networks a shared scan round keeps in s_scan_cache -- every
 * current caller asks for <=32, so this never truncates anyone in practice
 * (see wifi__scan_poll()). */
#define WIFI__SCAN_CACHE_MAX 32
#define WIFI__STATUS_ICON_KEY "core.wifi"
#define WIFI__AP_STATUS_ICON_KEY "core.wifi_ap"
#define WIFI__CONNECT_TASK_STACK 6144

static const char *const TAG = "bruce_wifi";
static StaticSemaphore_t s_wifi_mutex_storage;
static SemaphoreHandle_t s_wifi_mutex;
static EventGroupHandle_t s_wifi_events;
static esp_netif_t *s_sta_netif;
static esp_netif_t *s_ap_netif;
static bool s_initialized;
static bool s_started;
static bool s_ap_running;
static char s_active_ssid[CONFIG__WIFI_SSID_MAX_LEN + 1];
static char s_ip_buffer[16];
static char s_mac_buffer[18];

/* Only one scan can be in flight on the radio; concurrent wifi__scan_start()
 * callers join the same round rather than restarting it. s_scan_refcount is
 * how many haven't resolved it yet; s_scan_cache is that round's results,
 * fetched from the driver once and shared out (guarded by s_wifi_mutex). */
static int s_scan_refcount;
static bool s_scan_cache_ready;
static int s_scan_cache_result;
static wifi__network_t s_scan_cache[WIFI__SCAN_CACHE_MAX];

static const uint8_t s_wifi_status_icon[] = {
    0x3F, 0xE0,
    0x60, 0x30,
    0x00, 0x00,
    0x0F, 0x80,
    0x18, 0xC0,
    0x00, 0x00,
    0x07, 0x00,
    0x07, 0x00,
};

static void wifi__set_connected(bool connected) {
    if (connected) {
        xEventGroupSetBits(s_wifi_events, WIFI__CONNECTED_BIT);
        (void)status_icon__push(WIFI__STATUS_ICON_KEY, s_wifi_status_icon, 13, 8);
    } else {
        xEventGroupClearBits(s_wifi_events, WIFI__CONNECTED_BIT);
        (void)status_icon__remove(WIFI__STATUS_ICON_KEY);
    }
}

static void wifi__copy(char *destination, size_t destination_size, const char *source) {
    if (destination == NULL || destination_size == 0) { return; }
    strncpy(destination, source != NULL ? source : "", destination_size - 1);
    destination[destination_size - 1] = '\0';
}

static void wifi__event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data) {
    (void)arg;
    (void)event_data;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    if (!s_initialized || s_wifi_events == NULL) {
        xSemaphoreGive(s_wifi_mutex);
        return;
    }
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi__set_connected(false);
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        wifi__set_connected(true);
        clock__notify_network_connected();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_START) {
        xEventGroupSetBits(s_wifi_events, WIFI__AP_BIT);
        (void)status_icon__push_named(WIFI__AP_STATUS_ICON_KEY, "access-point");
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_STOP) {
        xEventGroupClearBits(s_wifi_events, WIFI__AP_BIT);
        (void)status_icon__remove(WIFI__AP_STATUS_ICON_KEY);
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_SCAN_DONE) {
        xEventGroupSetBits(s_wifi_events, WIFI__SCAN_DONE_BIT);
    }
    xSemaphoreGive(s_wifi_mutex);
}

/* wifi__hold_awake() holders: while any, the radio doesn't sleep between
 * beacons (ESP-IDF's default modem sleep, which delays each packet up to a
 * beacon interval: ~55 ms more per request measured in screen sharing). */
static int s_awake_holders;

static void wifi__apply_power_save_locked(void) {
    if (!s_started) return;
    esp_err_t err = esp_wifi_set_ps(s_awake_holders > 0 ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM);
    /* Refused while Bluetooth shares the radio: it needs modem sleep. */
    if (err != ESP_OK) ESP_LOGW(TAG, "could not set Wi-Fi power save: %s", esp_err_to_name(err));
}

bruce_result_t wifi__hold_awake(bool awake) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_WIFI);
    if (permission != BRUCE_OK) return permission;
    if (s_wifi_mutex == NULL) return BRUCE_ERR_NOT_INITIALIZED;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    if (awake) s_awake_holders++;
    else if (s_awake_holders > 0) s_awake_holders--;
    wifi__apply_power_save_locked();
    xSemaphoreGive(s_wifi_mutex);
    return BRUCE_OK;
}

static bool wifi__start_locked(wifi_mode_t mode) {
    esp_err_t err = esp_wifi_set_mode(mode);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not select Wi-Fi mode: %s", esp_err_to_name(err));
        return false;
    }
    if (!s_started) {
        err = esp_wifi_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "could not start Wi-Fi: %s", esp_err_to_name(err));
            return false;
        }
        s_started = true;
        wifi__apply_power_save_locked();
    }
    return true;
}

bruce_result_t wifi__init(void) {
    if (s_wifi_mutex == NULL) { s_wifi_mutex = xSemaphoreCreateMutexStatic(&s_wifi_mutex_storage); }
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    if (s_initialized) {
        xSemaphoreGive(s_wifi_mutex);
        return BRUCE_OK;
    }

    if (!config__init()) {
        xSemaphoreGive(s_wifi_mutex);
        return BRUCE_ERR_IO;
    }
    s_wifi_events = xEventGroupCreate();
    if (s_wifi_events == NULL) {
        xSemaphoreGive(s_wifi_mutex);
        return BRUCE_ERR_NO_MEMORY;
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not initialize NVS: %s", esp_err_to_name(err));
        xSemaphoreGive(s_wifi_mutex);
        return BRUCE_ERR_IO;
    }

    bruce_result_t network_result = network__init();
    if (network_result != BRUCE_OK) {
        ESP_LOGE(TAG, "could not initialize network stack");
        xSemaphoreGive(s_wifi_mutex);
        return network_result;
    }
    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (s_sta_netif == NULL) {
        ESP_LOGE(TAG, "could not create station netif");
        xSemaphoreGive(s_wifi_mutex);
        return BRUCE_ERR_NO_MEMORY;
    }
    /* It keeps its address for a while after losing the access point. */
    (void)network__register(s_sta_netif, BRUCE_NETIF_WIFI_STATION, "wlan0", wifi__is_connected_internal);
    s_ap_netif = esp_netif_create_default_wifi_ap();
    if (s_ap_netif == NULL) {
        ESP_LOGE(TAG, "could not create access-point netif");
        xSemaphoreGive(s_wifi_mutex);
        return BRUCE_ERR_NO_MEMORY;
    }
    (void)network__register(s_ap_netif, BRUCE_NETIF_WIFI_AP, "ap0", NULL);
    /* On an ESP without Wi-Fi, esp_wifi_* reach the coprocessor's
     * (hal/drivers/coprocessor/hosted.h); held until wifi__disconnect(). */
    const hal_device_t *coprocessor = hal_device_find("coprocessor");
    if (coprocessor != NULL && hal_device_get(coprocessor) != BRUCE_OK) {
        xSemaphoreGive(s_wifi_mutex);
        return BRUCE_ERR_IO;
    }
    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not initialize Wi-Fi: %s", esp_err_to_name(err));
        hal_device_put(coprocessor);
        xSemaphoreGive(s_wifi_mutex);
        return BRUCE_ERR_IO;
    }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi__event_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi__event_handler, NULL);
    s_initialized = true;
    xSemaphoreGive(s_wifi_mutex);
    return BRUCE_OK;
}

bruce_result_t wifi__disconnect(void) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_WIFI);
    if (result != BRUCE_OK) return result;
    if (s_wifi_mutex == NULL) {
        (void)status_icon__remove(WIFI__STATUS_ICON_KEY);
        return BRUCE_OK;
    }

    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    if (!s_initialized) {
        xSemaphoreGive(s_wifi_mutex);
        (void)status_icon__remove(WIFI__STATUS_ICON_KEY);
        return BRUCE_OK;
    }

    wifi__set_connected(false);
    xEventGroupClearBits(s_wifi_events, WIFI__AP_BIT);
    (void)esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi__event_handler);
    (void)esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi__event_handler);

    esp_err_t stop_err = ESP_OK;
    if (s_started) {
        (void)esp_wifi_disconnect();
        stop_err = esp_wifi_stop();
        s_started = false;
    }
    esp_err_t deinit_err = esp_wifi_deinit();
    hal_device_put(hal_device_find("coprocessor"));
    if (s_sta_netif != NULL) {
        network__unregister(s_sta_netif);
        esp_netif_destroy_default_wifi(s_sta_netif);
        s_sta_netif = NULL;
    }
    if (s_ap_netif != NULL) {
        network__unregister(s_ap_netif);
        esp_netif_destroy_default_wifi(s_ap_netif);
        s_ap_netif = NULL;
    }
    vEventGroupDelete(s_wifi_events);
    s_wifi_events = NULL;
    s_initialized = false;
    s_ap_running = false;
    s_active_ssid[0] = '\0';
    (void)status_icon__remove(WIFI__AP_STATUS_ICON_KEY); /* No AP_STOP event once the driver is gone. */
    xSemaphoreGive(s_wifi_mutex);
    return stop_err == ESP_OK && deinit_err == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
}

/* One attempt at connecting to `ssid`/`password`, already validated and
 * Wi-Fi already initialized by wifi__connect() below, which also owns the
 * "connecting" status icon across every attempt (not pushed/removed here)
 * so retrying doesn't flicker it off and back on. */
static bruce_result_t wifi__connect_attempt(const char *ssid, const char *password, uint32_t timeout_ms) {
    wifi_config_t station = {0};
    wifi__copy((char *)station.sta.ssid, sizeof(station.sta.ssid), ssid);
    wifi__copy((char *)station.sta.password, sizeof(station.sta.password), password);

    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    if (!wifi__start_locked(WIFI_MODE_STA) || esp_wifi_set_config(WIFI_IF_STA, &station) != ESP_OK) {
        xSemaphoreGive(s_wifi_mutex);
        return BRUCE_ERR_IO;
    }
    s_ap_running = false;
    /* wifi__set_connected(false) removes the status icon outright (it also
     * runs on a real WIFI_EVENT_STA_DISCONNECTED, where there should be
     * nothing shown until a new attempt starts) -- re-pushed immediately
     * after rather than left off for the whole attempt, so there's no gap
     * between the "wifi-cancel" icon wifi__connect() below already showed
     * and this attempt actually starting. */
    wifi__set_connected(false);
    (void)status_icon__push_named(WIFI__STATUS_ICON_KEY, "wifi-cancel");
    esp_err_t err = esp_wifi_connect();
    xSemaphoreGive(s_wifi_mutex);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "could not connect to %s: %s", ssid, esp_err_to_name(err));
        return BRUCE_ERR_IO;
    }

    if (timeout_ms == 0) { timeout_ms = WIFI__DEFAULT_CONNECT_TIMEOUT_MS; }
    EventBits_t bits =
        xEventGroupWaitBits(s_wifi_events, WIFI__CONNECTED_BIT, pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms));
    if ((bits & WIFI__CONNECTED_BIT) == 0) return BRUCE_ERR_TIMEOUT;

    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    wifi__copy(s_active_ssid, sizeof(s_active_ssid), ssid);
    xSemaphoreGive(s_wifi_mutex);
    return BRUCE_OK;
}

/* A timeout is common enough on the first attempt alone (a slow handshake,
 * a momentarily busy AP, ...) that giving up immediately wastes a
 * perfectly good saved credential -- retried once before this reports
 * failure. Not retried for BRUCE_ERR_IO (esp_wifi_set_config()/
 * esp_wifi_connect() itself rejecting the request): that is a
 * configuration problem, not a transient one, and would just fail the
 * same way again. */
#define WIFI__CONNECT_MAX_ATTEMPTS 2u

/* The unchecked variants below do the work for both the public wifi__*
 * calls, which check the caller's `wifi` permission first, and Core's own
 * background connect task, which has no process to check. */
static bruce_result_t wifi__connect_unchecked(const char *ssid, const char *password, uint32_t timeout_ms) {
    if (ssid == NULL || ssid[0] == '\0' ||
        strnlen(ssid, CONFIG__WIFI_SSID_MAX_LEN + 1) > CONFIG__WIFI_SSID_MAX_LEN || password == NULL ||
        strnlen(password, CONFIG__WIFI_PASSWORD_MAX_LEN + 1) > CONFIG__WIFI_PASSWORD_MAX_LEN) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    /* Pushed before wifi__init() (which can itself take a couple of seconds
     * on a cold start -- NVS/driver/netif bring-up) rather than after, so
     * the user sees a response the instant Wi-Fi is turned on instead of a
     * blank status bar until init happens to finish. Removed below if
     * init itself fails, since there's nothing to cancel at that point. */
    (void)status_icon__push_named(WIFI__STATUS_ICON_KEY, "wifi-cancel");
    bruce_result_t result = wifi__init();
    if (result != BRUCE_OK) {
        (void)status_icon__remove(WIFI__STATUS_ICON_KEY);
        return result;
    }

    bruce_result_t attempt_result = BRUCE_ERR_TIMEOUT;
    for (uint32_t attempt = 0; attempt < WIFI__CONNECT_MAX_ATTEMPTS; ++attempt) {
        attempt_result = wifi__connect_attempt(ssid, password, timeout_ms);
        if (attempt_result == BRUCE_OK) return BRUCE_OK;
        if (attempt_result != BRUCE_ERR_TIMEOUT) break;
        ESP_LOGW(TAG, "wifi: connect to %s timed out, retrying once", ssid);
    }
    (void)status_icon__remove(WIFI__STATUS_ICON_KEY);
    return attempt_result;
}

bruce_result_t wifi__connect(const char *ssid, const char *password, uint32_t timeout_ms) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_WIFI);
    return result == BRUCE_OK ? wifi__connect_unchecked(ssid, password, timeout_ms) : result;
}

static bruce_result_t wifi__scan_start_unchecked(void) {
    bruce_result_t result = wifi__init();
    if (result != BRUCE_OK) return result;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    if (!wifi__start_locked(WIFI_MODE_STA)) {
        xSemaphoreGive(s_wifi_mutex);
        return BRUCE_ERR_IO;
    }
    if (s_scan_refcount == 0) {
        /* Fresh round: only clear the bit here, never in wifi__scan_poll(),
         * so multiple waiters can safely observe the same completion. */
        xEventGroupClearBits(s_wifi_events, WIFI__SCAN_DONE_BIT);
        s_scan_cache_ready = false;
        /* Non-blocking: esp_wifi scans on its own task and posts
         * WIFI_EVENT_SCAN_DONE, so we don't sit here holding s_wifi_mutex
         * for the whole scan (that used to stall every other wifi__*
         * caller in the system for as long as the scan took). */
        esp_err_t err = esp_wifi_scan_start(NULL, false);
        if (err != ESP_OK) {
            xSemaphoreGive(s_wifi_mutex);
            return BRUCE_ERR_IO;
        }
    } /* else: a round is already in flight or uncollected -- join it instead
       * of restarting the radio scan out from under that caller. */
    s_scan_refcount++;
    xSemaphoreGive(s_wifi_mutex);
    return BRUCE_OK;
}

/* s_wifi_mutex held. Runs once per round (guarded by s_scan_cache_ready):
 * fetches from the driver into s_scan_cache, freeing its AP list as a
 * side effect, so other waiters copy from the cache instead of each
 * fetching (and re-freeing) the same driver-owned list. */
static void wifi__scan_fill_cache_locked(void) {
    uint16_t found = 0;
    esp_wifi_scan_get_ap_num(&found);
    uint16_t to_cache = found > WIFI__SCAN_CACHE_MAX ? WIFI__SCAN_CACHE_MAX : found;
    s_scan_cache_result = 0;
    if (to_cache > 0) {
        wifi_ap_record_t *records = calloc(to_cache, sizeof(*records));
        if (records == NULL) {
            (void)esp_wifi_clear_ap_list();
            s_scan_cache_result = BRUCE_ERR_NO_MEMORY;
        } else {
            uint16_t record_count = to_cache;
            esp_err_t err = esp_wifi_scan_get_ap_records(&record_count, records);
            if (err == ESP_OK) {
                for (uint16_t i = 0; i < record_count; ++i) {
                    wifi__copy(
                        s_scan_cache[i].ssid, sizeof(s_scan_cache[i].ssid), (const char *)records[i].ssid
                    );
                    s_scan_cache[i].rssi = records[i].rssi;
                    s_scan_cache[i].channel = records[i].primary;
                    s_scan_cache[i].authmode = (uint8_t)records[i].authmode;
                }
                s_scan_cache_result = (int)record_count;
            } else {
                s_scan_cache_result = BRUCE_ERR_IO;
            }
            free(records);
        }
    } else if (found > 0) {
        (void)esp_wifi_clear_ap_list(); /* over WIFI__SCAN_CACHE_MAX -- still free the driver's list */
    }
    s_scan_cache_ready = true;
}

bruce_result_t wifi__scan_start(void) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_WIFI);
    return result == BRUCE_OK ? wifi__scan_start_unchecked() : result;
}

static int wifi__scan_poll_unchecked(wifi__network_t *networks, size_t capacity, uint32_t timeout_ms) {
    if (capacity != 0 && networks == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (s_wifi_events == NULL) return BRUCE_ERR_IO;

    /* pdFALSE clear-on-exit: FreeRTOS doesn't reliably wake multiple tasks
     * blocked on the same auto-clearing bit, so this stays level-triggered
     * until wifi__scan_start() clears it for the next round. A timeout here
     * leaves the round untouched -- call again to keep waiting. */
    EventBits_t scan_bits = xEventGroupWaitBits(
        s_wifi_events, WIFI__SCAN_DONE_BIT, pdFALSE, pdFALSE, pdMS_TO_TICKS(timeout_ms)
    );
    if ((scan_bits & WIFI__SCAN_DONE_BIT) == 0) { return BRUCE_ERR_TIMEOUT; }

    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    if (!s_scan_cache_ready) { wifi__scan_fill_cache_locked(); }

    int scan_result = s_scan_cache_result;
    if (scan_result > 0) {
        if (networks != NULL) {
            size_t to_copy = (size_t)scan_result < capacity ? (size_t)scan_result : capacity;
            for (size_t i = 0; i < to_copy; ++i) { networks[i] = s_scan_cache[i]; }
            scan_result = (int)to_copy;
        } else {
            scan_result = 0; /* caller didn't want records (capacity 0 / networks NULL) */
        }
    }

    /* Resolved -- once every joiner has too, drop the cache so the next
     * wifi__scan_start() starts a fresh scan instead of reusing this one. */
    if (s_scan_refcount > 0) s_scan_refcount--;
    if (s_scan_refcount == 0) s_scan_cache_ready = false;
    xSemaphoreGive(s_wifi_mutex);
    return scan_result;
}

int wifi__scan_poll(wifi__network_t *networks, size_t capacity, uint32_t timeout_ms) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_WIFI);
    return result == BRUCE_OK ? wifi__scan_poll_unchecked(networks, capacity, timeout_ms) : (int)result;
}

bruce_result_t wifi__scan_cancel(void) {
    if (s_wifi_events == NULL) return BRUCE_OK;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    if (s_scan_refcount > 0) s_scan_refcount--;
    bool last_waiter = s_scan_refcount == 0;
    if (last_waiter) s_scan_cache_ready = false;
    xSemaphoreGive(s_wifi_mutex);
    if (!last_waiter) return BRUCE_OK; /* someone else is still waiting on this round */
    return esp_wifi_scan_stop() == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO; /* best-effort */
}

static int wifi__scan_unchecked(wifi__network_t *networks, size_t capacity) {
    bruce_result_t result = wifi__scan_start_unchecked();
    if (result != BRUCE_OK) return (int)result;
    int scan_result = wifi__scan_poll_unchecked(networks, capacity, WIFI__SCAN_TIMEOUT_MS);
    if (scan_result == BRUCE_ERR_TIMEOUT) { (void)wifi__scan_cancel(); }
    return scan_result;
}

int wifi__scan(wifi__network_t *networks, size_t capacity) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_WIFI);
    return result == BRUCE_OK ? wifi__scan_unchecked(networks, capacity) : (int)result;
}

static bruce_result_t wifi__connect_known_unchecked(void) {
    if (wifi__is_connected_internal()) return BRUCE_OK;
    /* Shown from the very start of "wifi on" (this is what it calls first),
     * not just once wifi__connect() itself is about to block on a specific
     * candidate below -- otherwise it wouldn't appear until after the scan
     * below finishes and a saved network is actually found, which can take
     * a few seconds on its own. Removed below if nothing ever connects;
     * replaced by the real connected icon (same key) if something does. */
    (void)status_icon__push_named(WIFI__STATUS_ICON_KEY, "wifi-cancel");
    wifi__network_t networks[16];
    int count = wifi__scan_unchecked(networks, 16);
    if (count < 0) {
        (void)status_icon__remove(WIFI__STATUS_ICON_KEY);
        return (bruce_result_t)count;
    }
    /* Whether a saved credential matched a nearby SSID at all, kept separate
     * from whether connecting with it actually worked -- the two used to be
     * conflated into a single BRUCE_ERR_NOT_FOUND return either way, which is
     * where wifi_app_on()'s "No saved Wi-Fi network is in range" message
     * (only shown for BRUCE_ERR_NOT_FOUND) came from even when a saved
     * network truly was right there and matched, but the connect attempt
     * itself timed out or got rejected (e.g. a stale saved password) --
     * confirmed from a real device log where the saved and nearby SSIDs
     * were byte-for-byte identical, yet this still fell through to that
     * "not in range" message 10 seconds later. */
    bool attempted = false;
    bruce_result_t last_attempt_result = BRUCE_ERR_NOT_FOUND;
    for (int i = 0; i < count; ++i) {
        const bruce_config_wifi_credential_t *credential =
            config__find_wifi_credential(networks[i].ssid);
        if (credential != NULL) {
            attempted = true;
            last_attempt_result = wifi__connect_unchecked(
                credential->ssid, credential->password, WIFI__DEFAULT_CONNECT_TIMEOUT_MS
            );
            if (last_attempt_result == BRUCE_OK) return BRUCE_OK;
        }
    }
    (void)status_icon__remove(WIFI__STATUS_ICON_KEY);
    if (attempted) {
        ESP_LOGW(
            TAG, "wifi: a saved network was nearby but failed to connect: %d", (int)last_attempt_result
        );
        return last_attempt_result;
    }
    /* Genuinely nothing matched -- config__find_wifi_credential() above is
     * an exact strcmp() against the scanned SSID, so if a network that
     * looks saved still ends up here, the two strings differ in some way
     * that doesn't show up just reading the scan table (case, a trailing
     * space from how the credential was entered, ...). Logged in quotes,
     * both lists, so that's visible on the next read instead of having to
     * guess at it again. */
    size_t saved_count = config__wifi_credential_count();
    ESP_LOGW(
        TAG, "wifi: no saved credential matched any of %d nearby network(s) (%u saved):", count,
        (unsigned)saved_count
    );
    for (size_t i = 0; i < saved_count; ++i) {
        const bruce_config_wifi_credential_t *credential = config__wifi_credential_at(i);
        if (credential != NULL) ESP_LOGW(TAG, "  saved:  \"%s\"", credential->ssid);
    }
    for (int i = 0; i < count; ++i) { ESP_LOGW(TAG, "  nearby: \"%s\"", networks[i].ssid); }
    return BRUCE_ERR_NOT_FOUND;
}

bruce_result_t wifi__connect_known(void) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_WIFI);
    return result == BRUCE_OK ? wifi__connect_known_unchecked() : result;
}

/* One background wifi__connect_known() at a time; later starts join it. */
static portMUX_TYPE s_connect_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_connect_running;
static bruce_result_t s_connect_result = BRUCE_ERR_INVALID_STATE;

static void wifi__connect_known_task(void *arg) {
    (void)arg;
    bruce_result_t result = wifi__connect_known_unchecked();
    portENTER_CRITICAL(&s_connect_mux);
    s_connect_result = result;
    s_connect_running = false;
    portEXIT_CRITICAL(&s_connect_mux);
    vTaskDelete(NULL);
}

bruce_result_t wifi__connect_known_start(void) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_WIFI);
    return result == BRUCE_OK ? wifi__connect_known_start_internal() : result;
}

bruce_result_t wifi__connect_known_poll(void) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_WIFI);
    return result == BRUCE_OK ? wifi__connect_known_poll_internal() : result;
}

bruce_result_t wifi__connect_known_start_internal(void) {
    if (wifi__is_connected_internal()) return BRUCE_OK;

    portENTER_CRITICAL(&s_connect_mux);
    bool start = !s_connect_running;
    s_connect_running = true;
    portEXIT_CRITICAL(&s_connect_mux);
    if (!start) return BRUCE_OK;

    BaseType_t created =
        xTaskCreate(wifi__connect_known_task, "wifi_connect", WIFI__CONNECT_TASK_STACK, NULL, 4, NULL);
    if (created != pdPASS) {
        portENTER_CRITICAL(&s_connect_mux);
        s_connect_running = false;
        portEXIT_CRITICAL(&s_connect_mux);
        return BRUCE_ERR_NO_MEMORY;
    }
    return BRUCE_OK;
}

bruce_result_t wifi__connect_known_poll_internal(void) {
    portENTER_CRITICAL(&s_connect_mux);
    bool running = s_connect_running;
    bruce_result_t result = s_connect_result;
    portEXIT_CRITICAL(&s_connect_mux);
    if (running) return BRUCE_ERR_BUSY;
    return wifi__is_connected_internal() ? BRUCE_OK : result;
}

bruce_result_t wifi__setup_ap(void) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_WIFI);
    if (result != BRUCE_OK) return result;
    result = wifi__init();
    if (result != BRUCE_OK) return result;
    const char *ssid = config__get_wifi_ap_ssid();
    const char *password = config__get_wifi_ap_password();
    if (ssid == NULL || password == NULL) return BRUCE_ERR_IO;
    wifi_config_t ap = {0};
    wifi__copy((char *)ap.ap.ssid, sizeof(ap.ap.ssid), ssid);
    wifi__copy((char *)ap.ap.password, sizeof(ap.ap.password), password);
    ap.ap.ssid_len = strlen(ssid);
    ap.ap.channel = 6;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;

    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    bool started = wifi__start_locked(WIFI_MODE_AP) && esp_wifi_set_config(WIFI_IF_AP, &ap) == ESP_OK;
    if (started) {
        s_ap_running = true;
        wifi__copy(s_active_ssid, sizeof(s_active_ssid), ssid);
    }
    xSemaphoreGive(s_wifi_mutex);
    return started ? BRUCE_OK : BRUCE_ERR_IO;
}

bool wifi__is_connected(void) {
    if (permission__check(BRUCE_PERMISSION_WIFI) != BRUCE_OK) return false;
    return wifi__is_connected_internal();
}

bool wifi__is_connected_internal(void) {
    return s_wifi_events != NULL && (xEventGroupGetBits(s_wifi_events) & WIFI__CONNECTED_BIT) != 0;
}

bool wifi__is_ap_running(void) {
    if (permission__check(BRUCE_PERMISSION_WIFI) != BRUCE_OK) return false;
    return s_wifi_events != NULL && (xEventGroupGetBits(s_wifi_events) & WIFI__AP_BIT) != 0;
}

const char *wifi__get_ssid(void) {
    if (permission__check(BRUCE_PERMISSION_WIFI) != BRUCE_OK) return NULL;
    if (wifi__init() != BRUCE_OK) return NULL;
    xSemaphoreTake(s_wifi_mutex, portMAX_DELAY);
    bool present = s_active_ssid[0] != '\0';
    xSemaphoreGive(s_wifi_mutex);
    return present ? s_active_ssid : NULL;
}

const char *wifi__get_ip(void) {
    if (permission__check(BRUCE_PERMISSION_WIFI) != BRUCE_OK) return NULL;
    if (wifi__init() != BRUCE_OK) return NULL;
    esp_netif_t *netif = NULL;
    if (wifi__is_connected()) {
        netif = s_sta_netif;
    } else if (wifi__is_ap_running()) {
        netif = s_ap_netif;
    }
    esp_netif_ip_info_t info;
    if (netif == NULL || esp_netif_get_ip_info(netif, &info) != ESP_OK) { return NULL; }
    return inet_ntoa_r(info.ip, s_ip_buffer, sizeof(s_ip_buffer)) != NULL ? s_ip_buffer : NULL;
}

const char *wifi__get_mac(void) {
    if (permission__check(BRUCE_PERMISSION_WIFI) != BRUCE_OK) return NULL;
    uint8_t address[6];
    if (wifi__init() != BRUCE_OK) return NULL;
    if (esp_wifi_get_mac(WIFI_IF_STA, address) != ESP_OK) return NULL;
    snprintf(
        s_mac_buffer,
        sizeof(s_mac_buffer),
        "%02X:%02X:%02X:%02X:%02X:%02X",
        address[0],
        address[1],
        address[2],
        address[3],
        address[4],
        address[5]
    );
    return s_mac_buffer;
}
