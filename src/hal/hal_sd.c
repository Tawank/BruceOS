#include "hal_sd.h"

#include "esp_log.h"

static const hal_sd_api_t *hal_sd__api(const hal_device_t *device) {
    if (!hal_device_ready(device) || device->driver == NULL || device->driver->class_id != HAL_CLASS_SD) return NULL;
    return device->driver->api;
}

static bruce_result_t hal_sd__result(const hal_device_t *device, const char *step, esp_err_t error) {
    if (error == ESP_OK) return BRUCE_OK;
    ESP_LOGW("hal_sd", "%s: %s failed: %s", device->name, step, esp_err_to_name(error));
    return error == ESP_ERR_NO_MEM ? BRUCE_ERR_NO_MEMORY : BRUCE_ERR_IO;
}

bruce_result_t hal_sd_mount(const hal_device_t *device, const char *path, const esp_vfs_fat_mount_config_t *config,
                            sdmmc_card_t **out_card) {
    const hal_sd_api_t *api = hal_sd__api(device);
    if (api == NULL) return BRUCE_ERR_NOT_FOUND;
    return hal_sd__result(device, "mount", api->mount(device, path, config, out_card));
}

bruce_result_t hal_sd_card_init(const hal_device_t *device, sdmmc_card_t *card) {
    const hal_sd_api_t *api = hal_sd__api(device);
    return api != NULL ? hal_sd__result(device, "init", api->card_init(device, card)) : BRUCE_ERR_NOT_FOUND;
}

bruce_result_t hal_sd_card_deinit(const hal_device_t *device, sdmmc_card_t *card) {
    const hal_sd_api_t *api = hal_sd__api(device);
    return api != NULL ? hal_sd__result(device, "deinit", api->card_deinit(device, card)) : BRUCE_ERR_NOT_FOUND;
}
