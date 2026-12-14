#include "sdmmc.h"

#if CONFIG_SOC_SDMMC_HOST_SUPPORTED && !CONFIG_ESP_HOSTED_SDIO_SLOT_0

#include "driver/sdmmc_host.h"
#include "hal/hal_gpio.h"
#include "hal/hal_sd.h"
#include "sdmmc_cmd.h"

static bruce_result_t sd_mmc__probe(const hal_device_t *device) {
    static const char *const roles[] = {"clk", "cmd", "d0", "d1", "d2", "d3"};
    for (size_t i = 0; i < sizeof(roles) / sizeof(roles[0]); ++i) {
        if (hal_pin_soc_gpio(hal_device_pin(device, roles[i])) < 0) return BRUCE_ERR_INVALID_ARGUMENT;
    }
    return BRUCE_OK;
}

static void sd_mmc__setup(const hal_device_t *device, sdmmc_host_t *host, sdmmc_slot_config_t *slot) {
    *host = (sdmmc_host_t)SDMMC_HOST_DEFAULT();
    host->slot = SDMMC_HOST_SLOT_0;
    *slot = (sdmmc_slot_config_t)SDMMC_SLOT_CONFIG_DEFAULT();
    slot->width = 4;
    slot->clk = hal_pin_soc_gpio(hal_device_pin(device, "clk"));
    slot->cmd = hal_pin_soc_gpio(hal_device_pin(device, "cmd"));
    slot->d0 = hal_pin_soc_gpio(hal_device_pin(device, "d0"));
    slot->d1 = hal_pin_soc_gpio(hal_device_pin(device, "d1"));
    slot->d2 = hal_pin_soc_gpio(hal_device_pin(device, "d2"));
    slot->d3 = hal_pin_soc_gpio(hal_device_pin(device, "d3"));
    slot->flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
}

static esp_err_t sd_mmc__mount(const hal_device_t *device, const char *path, const esp_vfs_fat_mount_config_t *config,
                               sdmmc_card_t **out_card) {
    sdmmc_host_t host;
    sdmmc_slot_config_t slot;
    sd_mmc__setup(device, &host, &slot);
    return esp_vfs_fat_sdmmc_mount(path, &host, &slot, config, out_card);
}

static esp_err_t sd_mmc__card_init(const hal_device_t *device, sdmmc_card_t *card) {
    sdmmc_host_t host;
    sdmmc_slot_config_t slot;
    sd_mmc__setup(device, &host, &slot);
    esp_err_t error = sdmmc_host_init();
    if (error == ESP_OK) error = sdmmc_host_init_slot(host.slot, &slot);
    if (error != ESP_OK) return error;
    error = sdmmc_card_init(&host, card);
    if (error != ESP_OK) (void)sdmmc_host_deinit_slot(host.slot);
    return error;
}

static esp_err_t sd_mmc__card_deinit(const hal_device_t *device, sdmmc_card_t *card) {
    (void)device;
    return sdmmc_host_deinit_slot(card->host.slot);
}

static const hal_sd_api_t sd_mmc__api = {
    .mount = sd_mmc__mount,
    .card_init = sd_mmc__card_init,
    .card_deinit = sd_mmc__card_deinit,
};

const hal_driver_t sd_mmc_driver = {
    .name = "sd-mmc",
    .class_id = HAL_CLASS_SD,
    .probe = sd_mmc__probe,
    .api = &sd_mmc__api,
};

#endif
