#include "esp_ldo.h"

#include <stdio.h>

#include "soc/soc_caps.h"

#if SOC_GP_LDO_SUPPORTED

#include "esp_ldo_regulator.h"

static bruce_result_t esp_ldo__probe(const hal_device_t *device) {
    const esp_ldo_config_t *config = device->config;
    if (config == NULL || config->channel < 1 || config->channel > SOC_GP_LDO_NUM_UNITS)
        return BRUCE_ERR_INVALID_ARGUMENT;
    esp_ldo_channel_config_t ldo_config = {
        .chan_id = config->channel,
        .voltage_mv = config->voltage_mv,
    };
    esp_ldo_channel_handle_t handle = NULL;
    if (esp_ldo_acquire_channel(&ldo_config, &handle) != ESP_OK) return BRUCE_ERR_IO;
    device->state->data = handle;
    return BRUCE_OK;
}

static void esp_ldo__describe(const hal_device_t *device, char *out, size_t size) {
    const esp_ldo_config_t *config = device->config;
    snprintf(out, size, "VO%u at %u mV", config->channel, config->voltage_mv);
}

#else

static bruce_result_t esp_ldo__probe(const hal_device_t *device) {
    (void)device;
    return BRUCE_ERR_UNSUPPORTED;
}

static void esp_ldo__describe(const hal_device_t *device, char *out, size_t size) {
    (void)device;
    snprintf(out, size, "no LDOs on this chip");
}

#endif

const hal_driver_t esp_ldo_driver = {
    .name = "esp-ldo",
    .class_id = HAL_CLASS_NONE,
    .probe = esp_ldo__probe,
    .describe = esp_ldo__describe,
};
