#pragma once

#include "esp_vfs_fat.h"
#include "hal.h"
#include "sd_protocol_types.h"

/* An SD card slot. Its rails are the caller's to switch (hal_device_power()). */
typedef struct {
    /* Sets the card up and mounts its FAT; esp_vfs_fat_sdcard_unmount() undoes both. */
    esp_err_t (*mount)(const hal_device_t *device, const char *path, const esp_vfs_fat_mount_config_t *config,
                       sdmmc_card_t **out_card);
    /* Sets up the bare card, with no filesystem, for someone else to use. */
    esp_err_t (*card_init)(const hal_device_t *device, sdmmc_card_t *card);
    esp_err_t (*card_deinit)(const hal_device_t *device, sdmmc_card_t *card);
} hal_sd_api_t;

/* BRUCE_ERR_NOT_FOUND when `device` isn't a ready SD slot, BRUCE_ERR_IO when the card doesn't answer. */
bruce_result_t hal_sd_mount(const hal_device_t *device, const char *path, const esp_vfs_fat_mount_config_t *config,
                            sdmmc_card_t **out_card);
bruce_result_t hal_sd_card_init(const hal_device_t *device, sdmmc_card_t *card);
bruce_result_t hal_sd_card_deinit(const hal_device_t *device, sdmmc_card_t *card);
