#include "spi.h"

#include "driver/sdspi_host.h"
#include "hal/hal_gpio.h"
#include "hal/hal_sd.h"
#include "hal/hal_spi.h"
#include "sdmmc_cmd.h"

static bruce_result_t sd_spi__probe(const hal_device_t *device) {
    if (hal_spi_bus_config(device) == NULL || hal_pin_soc_gpio(hal_device_pin(device, "cs")) < 0)
        return BRUCE_ERR_INVALID_ARGUMENT;
    return BRUCE_OK;
}

static void sd_spi__setup(const hal_device_t *device, sdmmc_host_t *host, sdspi_device_config_t *slot) {
    const sd_spi_config_t *config = device->config;
    *host = (sdmmc_host_t)SDSPI_HOST_DEFAULT();
    host->slot = hal_spi_bus_config(device)->host;
    if (config != NULL) host->max_freq_khz = config->max_freq_khz;
    *slot = (sdspi_device_config_t)SDSPI_DEVICE_CONFIG_DEFAULT();
    slot->gpio_cs = hal_pin_soc_gpio(hal_device_pin(device, "cs"));
    slot->host_id = host->slot;
}

static esp_err_t sd_spi__mount(const hal_device_t *device, const char *path, const esp_vfs_fat_mount_config_t *config,
                               sdmmc_card_t **out_card) {
    sdmmc_host_t host;
    sdspi_device_config_t slot;
    sd_spi__setup(device, &host, &slot);
    return esp_vfs_fat_sdspi_mount(path, &host, &slot, config, out_card);
}

static esp_err_t sd_spi__card_init(const hal_device_t *device, sdmmc_card_t *card) {
    sdmmc_host_t host;
    sdspi_device_config_t slot;
    sd_spi__setup(device, &host, &slot);
    sdspi_dev_handle_t handle = -1;
    esp_err_t error = sdspi_host_init_device(&slot, &handle);
    if (error != ESP_OK) return error;
    host.slot = handle;
    error = sdmmc_card_init(&host, card);
    if (error != ESP_OK) (void)sdspi_host_remove_device(handle);
    return error;
}

static esp_err_t sd_spi__card_deinit(const hal_device_t *device, sdmmc_card_t *card) {
    (void)device;
    (void)sdspi_host_remove_device(card->host.slot);
    return ESP_OK;
}

static const hal_sd_api_t sd_spi__api = {
    .mount = sd_spi__mount,
    .card_init = sd_spi__card_init,
    .card_deinit = sd_spi__card_deinit,
};

const hal_driver_t sd_spi_driver = {
    .name = "sd-spi",
    .class_id = HAL_CLASS_SD,
    .probe = sd_spi__probe,
    .api = &sd_spi__api,
};
