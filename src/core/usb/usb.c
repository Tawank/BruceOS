#include "usb_internal.h"

#include "sdkconfig.h"

#include "core/config/config.h"
#include "core/hid/hid_text.h"
#include "core_sdk/device.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#if CONFIG_SOC_USB_OTG_SUPPORTED
#include "esp_private/usb_phy.h"
#endif

/* Host stops on its own task: how long a switch waits for it. */
#define USB__HOST_STOP_MS 3000
#define USB__STEP_MS 10

static const char *const TAG = "usb";
static StaticSemaphore_t s_lock_storage;
static SemaphoreHandle_t s_lock;
static portMUX_TYPE s_lock_mux = portMUX_INITIALIZER_UNLOCKED;

#if CONFIG_SOC_USB_OTG_SUPPORTED
static usb_phy_handle_t s_console_phy; /* The PHY given back to the console, once taken. */

void usb__console_detach(void) {
    if (s_console_phy != NULL && usb_del_phy(s_console_phy) == ESP_OK) s_console_phy = NULL;
}

void usb__console_attach(void) {
    const usb_phy_config_t console = {.controller = USB_PHY_CTRL_SERIAL_JTAG, .target = USB_PHY_TARGET_INT};
    if (usb_new_phy(&console, &s_console_phy) != ESP_OK) s_console_phy = NULL;
}
#else
void usb__console_detach(void) {}

void usb__console_attach(void) {}
#endif

static void usb__lock(void) {
    portENTER_CRITICAL(&s_lock_mux);
    if (s_lock == NULL) s_lock = xSemaphoreCreateMutexStatic(&s_lock_storage);
    portEXIT_CRITICAL(&s_lock_mux);
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void usb__unlock(void) { xSemaphoreGive(s_lock); }

bool usb__mode_supported(bruce_usb_mode_t mode) {
    switch (mode) {
        case BRUCE_USB_MODE_CONSOLE: return true;
        case BRUCE_USB_MODE_HOST: return usb_host__supported();
        default: return usb_device__supported(mode);
    }
}

bruce_usb_mode_t usb__mode(void) {
    if (device__usb_host_state() != BRUCE_USB_HOST_OFF) return BRUCE_USB_MODE_HOST;
    return usb_device__mode();
}

static void usb__stop_locked(void) {
    if (device__usb_host_state() != BRUCE_USB_HOST_OFF) {
        (void)device__usb_host_stop();
        for (int waited = 0; device__usb_host_state() != BRUCE_USB_HOST_OFF && waited < USB__HOST_STOP_MS;
             waited += USB__STEP_MS) {
            vTaskDelay(pdMS_TO_TICKS(USB__STEP_MS));
        }
    }
    usb_device__stop();
}

bruce_result_t usb__set_mode(bruce_usb_mode_t mode) {
    if ((int)mode < 0 || mode >= BRUCE_USB_MODE_COUNT) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!usb__mode_supported(mode)) return BRUCE_ERR_UNSUPPORTED;
    usb__lock();
    bruce_result_t result = BRUCE_OK;
    if (usb__mode() != mode) {
        usb__stop_locked();
        if (device__usb_host_state() != BRUCE_USB_HOST_OFF) {
            result = BRUCE_ERR_TIMEOUT;
        } else if (mode == BRUCE_USB_MODE_HOST) {
            result = device__usb_host_start();
        } else if (mode != BRUCE_USB_MODE_CONSOLE) {
            result = usb_device__start(mode);
        }
    }
    usb__unlock();
    return result;
}

bool usb__host_by_default(void) { return usb_host__stays_on(); }

/* The setting stores Console for Host: Host by default where it stays on. */
bruce_usb_mode_t usb__boot_mode(void) {
    int mode = config__get_usb_boot_mode();
    if (mode <= BRUCE_USB_MODE_HOST || mode >= BRUCE_USB_MODE_COUNT) {
        return usb__host_by_default() ? BRUCE_USB_MODE_HOST : BRUCE_USB_MODE_CONSOLE;
    }
    return (bruce_usb_mode_t)mode;
}

bruce_result_t usb__set_boot_mode(bruce_usb_mode_t mode) {
    if ((int)mode < 0 || mode >= BRUCE_USB_MODE_COUNT) return BRUCE_ERR_INVALID_ARGUMENT;
    if (mode == BRUCE_USB_MODE_HOST) mode = BRUCE_USB_MODE_CONSOLE;
    return config__set_usb_boot_mode((int)mode);
}

bool usb__hid_text_key(char c, uint8_t *out_modifiers, uint8_t *out_key) {
    bool shift = false;
    if (!hid_text__key(c, out_key, &shift)) return false;
    if (out_modifiers != NULL) *out_modifiers = shift ? BRUCE_USB_HID_MOD_LSHIFT : 0;
    return true;
}

bool usb__connected(void) {
    if (device__usb_host_state() != BRUCE_USB_HOST_OFF) return device__usb_host_state() == BRUCE_USB_HOST_CONNECTED;
    return usb_device__connected();
}

void usb__init(void) {
    bruce_usb_mode_t mode = usb__boot_mode();
    if (mode == BRUCE_USB_MODE_CONSOLE) return;
    bruce_result_t result = usb__set_mode(mode);
    if (result != BRUCE_OK) ESP_LOGW(TAG, "could not start USB mode %d at boot: %d", (int)mode, (int)result);
}
