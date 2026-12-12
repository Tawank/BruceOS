#pragma once

/* Core-private VFS/storage bootstrap.  Process-owned opaque file handles are
 * declared in the public <bruce/storage.h> SDK header. */

#include <stdbool.h>
#include <stddef.h>

#include "core_sdk/storage.h" // IWYU pragma: export
#include "sd_protocol_types.h"

/* All paths are VFS paths: internal files use /..., SD files use /sdcard/....
 * An empty mount path registers LittleFS as the fallback VFS (root filesystem).
 * A single "/" is not a valid VFS prefix because it is shorter than two chars. */
#define STORAGE__MOUNT_PATH ""
#define STORAGE__SD_MOUNT_PATH "/sdcard"
/* A USB pendrive in Host mode (core/usb/usb_drive.c). */
#define STORAGE__USB_MOUNT_PATH "/usb"

typedef struct {
    int host;
    int cmd_gpio; /* SPI MOSI */
    int d0_gpio;  /* SPI MISO */
    int d1_gpio;
    int d2_gpio;
    int clk_gpio;
    int d3_gpio;  /* SPI CS */
} storage__sd_config_t;

bool storage__init(void);
bool storage__mkdir_internal(const char *path);
bool storage__exists_internal(const char *path);
bool storage__read_file(const char *path, char **data, size_t *size);
bool storage__write_file_atomic(const char *path, const void *data, size_t size);
bool storage__remove_internal(const char *path);
bool storage__rename_internal(const char *from, const char *to);
bool storage__get_usage_internal(const char *path, size_t *total_bytes, size_t *used_bytes);

/* Whole directory trees, for core/appdata. A missing `path` counts as empty. */
bruce_result_t storage__tree_size_internal(const char *path, size_t *out_bytes);
bruce_result_t storage__tree_copy_internal(const char *from, const char *to);
bruce_result_t storage__tree_remove_internal(const char *path);
bool storage__is_sd_path(const char *path);
bool storage__is_usb_path(const char *path);

/* SD is optional and board-specific. The caller supplies the SPI host and pins. */
bool storage__sd_mount(const storage__sd_config_t *config);
bruce_result_t storage__sd_unmount(void);
bool storage__sd_is_ready(void);

/* Hands the SD card to someone else (core/usb's USB Drive mode): unmounts
 * its filesystem and gives back the card, initialized and its own again.
 * Until storage__sd_reclaim() the SD card is absent for everyone here.
 * BRUCE_ERR_NOT_FOUND without a card, BRUCE_ERR_BUSY while a file on it is
 * open through storage__open(). */
bruce_result_t storage__sd_lend(sdmmc_card_t **out_card);
/* Takes the lent card back and mounts it again; true once mounted. */
bool storage__sd_reclaim(void);

/* A USB pendrive, mounted by core/usb/usb_drive.c at STORAGE__USB_MOUNT_PATH:
 * storage__usb_prepare() makes its mount directory before the filesystem is
 * registered there, storage__usb_attached() makes its paths usable, and
 * storage__usb_detached() stops them (waiting for a call in progress) before
 * the filesystem goes. Until attached, /usb paths fail rather than reach the
 * internal storage under it. */
bool storage__usb_prepare(void);
void storage__usb_attached(uint64_t capacity);
void storage__usb_detached(void);
/* After the filesystem is gone: removes the empty mount directory. */
void storage__usb_unmounted(void);
bool storage__usb_is_ready(void);
bool storage__get_usb_capacity(uint64_t *out_size);

/* `path` is where another filesystem is mounted (/sdcard, /usb or an extra partition). */
bool storage__is_mount_point(const char *path);
bool storage__get_sd_capacity(uint64_t *out_size);
bool storage__is_internal_partition_mounted(const char *label);

/* Mounts an extra internal LittleFS partition - one core/partition_manager
 * (the "bparted" command) created with a label other than the root
 * "littlefs" or the reserved "swap" - at `mount_point`. Formats it first if
 * it has never been formatted, exactly as the root partition is. Returns
 * BRUCE_ERR_NOT_FOUND when no such partition exists, BRUCE_ERR_ALREADY_EXISTS
 * when `label` is already mounted (root included) or `mount_point` is
 * already in use, and BRUCE_ERR_IO if the mount itself fails. */
bruce_result_t storage__mount_partition(const char *label, const char *mount_point);

/* Reverses storage__mount_partition(), addressed by either the label or the
 * mount point it was given. BRUCE_ERR_NOT_FOUND if neither matches a
 * currently-mounted extra partition; BRUCE_ERR_BUSY while a file opened
 * through storage__open() is still under it. */
bruce_result_t storage__unmount_partition(const char *label_or_mount_point);

/* Where `label` is mounted right now: "/" for the root partition, the path
 * it was given for one mounted via storage__mount_partition(). Returns false
 * (leaving `out` untouched) when `label` is not mounted internally. */
bool storage__internal_mount_point(const char *label, char *out, size_t capacity);

void storage__free(void *data);
