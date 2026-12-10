#include "hosted.h"

#include <stdio.h>

#include "sdkconfig.h"

#if CONFIG_ESP_HOSTED_ENABLED

#include "esp_hosted.h"

#include "esp_hosted_transport_config.h"
#include "esp_log.h"
#include "hal/hal_gpio.h"

#define TAG "esp-hosted"

/* ESP-Hosted's reset sequence gives electrical levels. */
static esp_err_t esp_hosted__set_enable(void *context, bool level) {
    const hal_pin_t *enable = context;
    bool active = level != ((enable->flags & HAL_PIN_ACTIVE_LOW) != 0);
    return hal_pin_set(enable, active) == BRUCE_OK ? ESP_OK : ESP_FAIL;
}

static bruce_result_t esp_hosted__probe(const hal_device_t *device) {
    const hal_pin_t *enable = hal_device_pin(device, "enable");
    if (enable == NULL) return BRUCE_OK;
#if CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE
    if (esp_hosted_sdio_set_reset_callback(esp_hosted__set_enable, (void *)enable) != ESP_TRANSPORT_OK)
        return BRUCE_ERR_IO;
#endif
    /* Held in reset until its first user. */
    return hal_pin_set(enable, false);
}

static bruce_result_t esp_hosted__start(const hal_device_t *device) {
    (void)hal_device_power(device, true);
    /* esp_hosted_init() sets the transport up; esp_wifi_init() would connect
     * by itself, but the Bluetooth controller calls need the link already
     * up. Connecting resets the coprocessor first. */
    int error = esp_hosted_init();
    if (error == ESP_OK) error = esp_hosted_connect_to_slave();
    if (error != ESP_OK) {
        /* The transport stays set up (esp_hosted_init() is done once until
         * esp_hosted_deinit()); the next start connects again. */
        ESP_LOGE(TAG, "%s: link did not come up (%d)", device->name, error);
        (void)hal_pin_set(hal_device_pin(device, "enable"), false);
        (void)hal_device_power(device, false);
        return BRUCE_ERR_IO;
    }
    return BRUCE_OK;
}

static void esp_hosted__stop(const hal_device_t *device) {
    (void)esp_hosted_deinit();
    (void)hal_pin_set(hal_device_pin(device, "enable"), false);
    (void)hal_device_power(device, false);
}

static void esp_hosted__describe(const hal_device_t *device, char *out, size_t size) {
    if (device->state->users > 0) {
        snprintf(out, size, "link up, %d users", device->state->users);
    } else {
        snprintf(out, size, "off");
    }
}

#else

static bruce_result_t esp_hosted__probe(const hal_device_t *device) {
    (void)device;
    return BRUCE_ERR_UNSUPPORTED;
}

static bruce_result_t esp_hosted__start(const hal_device_t *device) {
    (void)device;
    return BRUCE_ERR_UNSUPPORTED;
}

static void esp_hosted__stop(const hal_device_t *device) { (void)device; }

static void esp_hosted__describe(const hal_device_t *device, char *out, size_t size) {
    (void)device;
    snprintf(out, size, "ESP-Hosted not built in");
}

#endif

const hal_driver_t esp_hosted_driver = {
    .name = "esp-hosted",
    .class_id = HAL_CLASS_NONE,
    .probe = esp_hosted__probe,
    .start = esp_hosted__start,
    .stop = esp_hosted__stop,
    .describe = esp_hosted__describe,
};
