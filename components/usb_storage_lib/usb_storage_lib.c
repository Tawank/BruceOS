/* The usb_storage library's entry point (see src/core/usb/usb_storage_lib.h):
 * esp_tinyusb's MSC and MTP drivers wrapped for core/usb/usb_device.c. */
#include <string.h>

#include "device/usbd_pvt.h"
#include "tinyusb_msc.h"
#include "tinyusb_mtp.h"
#include "usb_storage_lib.h"

static const usbd_class_driver_t s_msc_driver = {
    .name = "MSC",
    .init = mscd_init,
    .deinit = mscd_deinit,
    .reset = mscd_reset,
    .open = mscd_open,
    .control_xfer_cb = mscd_control_xfer_cb,
    .xfer_cb = mscd_xfer_cb,
};

static const usbd_class_driver_t s_mtp_driver = {
    .name = "MTP",
    .init = mtpd_init,
    .deinit = mtpd_deinit,
    .reset = mtpd_reset,
    .open = mtpd_open,
    .control_xfer_cb = mtpd_control_xfer_cb,
    .xfer_cb = mtpd_xfer_cb,
};

static tinyusb_msc_storage_handle_t s_drive;

static void usb_storage_lib__drive_stop(void) {
    if (s_drive != NULL) (void)tinyusb_msc_delete_storage(s_drive);
    s_drive = NULL;
    (void)tinyusb_msc_uninstall_driver();
}

static esp_err_t usb_storage_lib__drive_start(void *card) {
    if (card == NULL) return ESP_ERR_INVALID_ARG;
    /* The computer alone owns the card: never mounted here behind its back. */
    const tinyusb_msc_driver_config_t driver = {.user_flags.auto_mount_off = 1};
    const tinyusb_msc_storage_config_t storage = {
        .medium.card = card,
        .mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB,
        .fat_fs.do_not_format = true,
    };
    esp_err_t err = tinyusb_msc_install_driver(&driver);
    if (err == ESP_OK) err = tinyusb_msc_new_storage_sdmmc(&storage, &s_drive);
    if (err != ESP_OK) usb_storage_lib__drive_stop();
    return err;
}

static void usb_storage_lib__mtp_stop(void) {
    (void)tinyusb_mtp_uninstall_driver();
    tinyusb_mtp_set_hooks(NULL);
}

static esp_err_t usb_storage_lib__mtp_start(const usb_storage_lib_mtp_config_t *config) {
    if (config == NULL || config->storage_count == 0) return ESP_ERR_INVALID_ARG;
    const tinyusb_mtp_hooks_t hooks = {.space = config->space, .hidden = config->hidden};
    tinyusb_mtp_set_hooks(&hooks);
    const tinyusb_mtp_driver_config_t driver = {
        .manufacturer = config->manufacturer, .model = config->model, .friendly_name = config->model};
    esp_err_t err = tinyusb_mtp_install_driver(&driver);
    for (size_t i = 0; err == ESP_OK && i < config->storage_count && i < USB_STORAGE_LIB_MTP_MAX_STORAGES; ++i) {
        const tinyusb_mtp_storage_config_t storage = {
            .base_path = config->storages[i].base_path,
            .display_name = config->storages[i].name,
            .removable = config->storages[i].removable,
        };
        esp_err_t registered = tinyusb_mtp_register_storage(&storage, NULL);
        if (i == 0) err = registered;
    }
    if (err != ESP_OK) usb_storage_lib__mtp_stop();
    return err;
}

static const usb_storage_lib_t s_lib = {
    .abi = USB_STORAGE_LIB_ABI,
    .msc_driver = &s_msc_driver,
    .mtp_driver = &s_mtp_driver,
    .drive_start = usb_storage_lib__drive_start,
    .drive_stop = usb_storage_lib__drive_stop,
    .mtp_start = usb_storage_lib__mtp_start,
    .mtp_stop = usb_storage_lib__mtp_stop,
};

const usb_storage_lib_t *lib_main(void) { return &s_lib; }
