#pragma once

/* The usb_storage library in /lib (components/usb_storage_lib): USB Drive
 * (MSC) and MTP as TinyUSB class drivers. The firmware keeps TinyUSB itself
 * and HID; core/usb/usb_device.c loads this for the Drive and MTP modes and
 * hands its driver to TinyUSB through usbd_app_driver_get_cb(). Plain C
 * types only: the library is built against TinyUSB, Core against this. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/* Bump on any change below; Core refuses a library built for another. */
#define USB_STORAGE_LIB_ABI 1
#define USB_STORAGE_LIB_MTP_MAX_STORAGES 3

typedef struct {
    const char *base_path; /* VFS path, e.g. "/" or "/sdcard". */
    const char *name;      /* Shown on the computer. */
    bool removable;
} usb_storage_lib_mtp_storage_t;

typedef struct {
    const char *manufacturer;
    const char *model;
    /* Total and free bytes of the filesystem holding base_path. */
    esp_err_t (*space)(const char *base_path, uint64_t *total, uint64_t *free_bytes);
    /* True hides a path (another filesystem's mount directory) from the computer. */
    bool (*hidden)(const char *path);
    size_t storage_count;
    usb_storage_lib_mtp_storage_t storages[USB_STORAGE_LIB_MTP_MAX_STORAGES];
} usb_storage_lib_mtp_config_t;

typedef struct {
    uint32_t abi;
    /* TinyUSB's usbd_class_driver_t for each class, for usbd_app_driver_get_cb(). */
    const void *msc_driver;
    const void *mtp_driver;
    /* `card`: an initialized sdmmc_card_t the computer gets for itself (no automount). */
    esp_err_t (*drive_start)(void *card);
    void (*drive_stop)(void);
    /* The first storage must register; later ones that fail are skipped. */
    esp_err_t (*mtp_start)(const usb_storage_lib_mtp_config_t *config);
    void (*mtp_stop)(void);
} usb_storage_lib_t;
