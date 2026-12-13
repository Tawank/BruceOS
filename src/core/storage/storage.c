#include "storage.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <dirent.h>
#include <errno.h> // IWYU pragma: export
#include <fcntl.h>
#include <sys/stat.h>

#include "sdkconfig.h"
#if CONFIG_BRUCE_SD_NATIVE
#include "driver/sdmmc_host.h"
#else
#include "driver/sdspi_host.h"
#endif
#include "esp_private/spi_common_internal.h"
#include "esp_err.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdmmc_cmd.h"
#include "spi_flash_mmap.h"

#include "core/appdata/appdata.h"
#include "core/partition_manager/partition_manager.h"
#include "core/process/process.h"
#include "core_sdk/permission.h"
#include "core_sdk/storage.h"

#define STORAGE__PATH_MAX 192

static const char *const TAG = "bruce_storage";
static StaticSemaphore_t s_storage_mutex_storage;
static SemaphoreHandle_t s_storage_mutex;
static portMUX_TYPE s_storage_init_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_initialized;
static bool s_ready;
static bool s_sd_ready;
static bool s_sd_bus_owned;
static int s_sd_host;
static sdmmc_card_t *s_sd_card;
/* The pins of the last mount, for remounting after storage__sd_lend(). */
static storage__sd_config_t s_sd_config;
/* storage__sd_lend() gave the card away: no filesystem, no remount. */
static bool s_sd_lent;
static struct {
    bool ready;
    uint64_t capacity;
} s_usb[STORAGE__USB_DRIVE_COUNT];

static const char *const s_usb_mount_paths[] = {STORAGE__USB_MOUNT_PATH, "/usb1", "/usb2"};
static const esp_partition_t *s_littlefs_partition;

/* Extra internal LittleFS partitions mounted via storage__mount_partition()
 * (core/partition_manager entries besides the root "littlefs" and "swap").
 * At most BRUCE_PARTITION_MAX_ENTRIES can ever exist, root and swap included,
 * so that bounds this table too. label/mount_point are heap-allocated: they
 * are set once per mount and freed on unmount, so there is no point paying
 * for BRUCE_PARTITION_LABEL_MAX/STORAGE__PATH_MAX of static storage per slot. */
typedef struct {
    bool in_use;
    char *label;
    char *mount_point;
} storage__extra_mount_t;

static storage__extra_mount_t s_extra_mounts[BRUCE_PARTITION_MAX_ENTRIES];

static bool storage__is_protected_path(const char *path);
static bool storage__is_valid_public_path(const char *path);
static bool storage__has_open_sd_files_locked(void);
static int storage__extra_mount_find_by_label_locked(const char *label);
static int storage__extra_mount_find_by_point_locked(const char *mount_point);
static int storage__extra_mount_index_for_path_locked(const char *path);
static bool storage__extra_mount_has_open_files_locked(int index);

static void storage__lock(void) {
    if (s_storage_mutex == NULL) {
        portENTER_CRITICAL(&s_storage_init_mux);
        if (s_storage_mutex == NULL) s_storage_mutex = xSemaphoreCreateMutexStatic(&s_storage_mutex_storage);
        portEXIT_CRITICAL(&s_storage_init_mux);
    }
    xSemaphoreTake(s_storage_mutex, portMAX_DELAY);
}

static void storage__unlock(void) { xSemaphoreGive(s_storage_mutex); }

static char *storage__strdup(const char *value) {
    size_t length = strlen(value) + 1;
    char *copy = malloc(length);
    if (copy != NULL) memcpy(copy, value, length);
    return copy;
}

/* VFS registrations make a mount path directly addressable, but the root
 * fallback filesystem only enumerates mount points that also exist as real
 * directories. Create that backing entry before registering the VFS so
 * storage__list("/") (and therefore ls/Filemanager) can discover it. */
static bool storage__ensure_mount_directory_locked(const char *path, bool *out_created) {
    if (out_created != NULL) *out_created = false;
    struct stat path_stat;
    if (stat(path, &path_stat) == 0) return S_ISDIR(path_stat.st_mode);
    if (errno != ENOENT || mkdir(path, 0775) != 0) return false;
    if (out_created != NULL) *out_created = true;
    return true;
}

static bool storage__littlefs_metadata_erased(const esp_partition_t *partition) {
    uint8_t buffer[256];
    size_t check_size = partition->size < 2 * SPI_FLASH_SEC_SIZE ? partition->size : 2 * SPI_FLASH_SEC_SIZE;
    for (size_t offset = 0; offset < check_size; offset += sizeof(buffer)) {
        size_t chunk = check_size - offset < sizeof(buffer) ? check_size - offset : sizeof(buffer);
        if (esp_partition_read(partition, offset, buffer, chunk) != ESP_OK) return false;
        for (size_t i = 0; i < chunk; ++i) {
            if (buffer[i] != 0xff) return false;
        }
    }
    return true;
}

static esp_err_t storage__mount_internal(void) {
    /* core/partition_manager owns everything after the static partitions in
     * partitions.csv: by default (no user partition table ever committed)
     * that's the exact legacy layout below - one littlefs partition
     * spanning all remaining flash - but a committed table can carve that
     * space into a "swap" partition, additional labeled littlefs volumes,
     * etc. Either way it hands back the entry labeled "littlefs" already
     * registered as an esp_partition_t, ready to mount exactly as before. */
    bool layout_owned = false;
    if (partition_manager__init_for_storage(&s_littlefs_partition, &layout_owned) != BRUCE_OK ||
        s_littlefs_partition == NULL) {
        return ESP_FAIL;
    }

    const esp_vfs_littlefs_conf_t config = {
        .base_path = STORAGE__MOUNT_PATH,
        .partition_label = NULL,
        .partition = s_littlefs_partition,
#ifdef CONFIG_BRUCE_QEMU_TEST_MODE
        /* QEMU's offline flash image does not preserve erased bytes in the
         * dynamically registered root volume. It must be formatted on first
         * boot, unlike a physical device where mount corruption is retained. */
        .format_if_mount_failed = true,
#else
        .format_if_mount_failed = false,
#endif
        .grow_on_mount = true,
    };
    esp_err_t err = esp_vfs_littlefs_register(&config);
    if (err != ESP_OK && (storage__littlefs_metadata_erased(s_littlefs_partition) || !layout_owned)) {
        ESP_LOGW(TAG, "formatting unclaimed internal storage after mount failure");
        err = esp_littlefs_format_partition(s_littlefs_partition);
        if (err == ESP_OK) err = esp_vfs_littlefs_register(&config);
    }
    if (err == ESP_OK) {
        ESP_LOGI(
            TAG,
            "mounted internal storage at 0x%zx (%zu bytes)",
            (size_t)s_littlefs_partition->address,
            s_littlefs_partition->size
        );
        if (partition_manager__claim_layout() != BRUCE_OK) {
            ESP_LOGW(TAG, "could not mark internal storage as Bruce-owned");
        }
    }
    return err;
}

bool storage__init(void) {
    storage__lock();
    if (!s_initialized) {
        esp_err_t err = storage__mount_internal();
        s_ready = err == ESP_OK || err == ESP_ERR_INVALID_STATE;
        s_initialized = true;
        if (!s_ready) ESP_LOGE(TAG, "could not mount internal storage: %s", esp_err_to_name(err));
    }
    bool ready = s_ready;
    storage__unlock();
    return ready;
}

bool storage__mkdir_internal(const char *path) {
    if (path == NULL || path[0] != '/') return false;
    /* stat()/mkdir() below can block on flash I/O; a force-kill must not
     * delete this task while it holds s_storage_mutex mid-syscall, or every
     * later storage__* call would deadlock on the now-unreleasable mutex.
     * operation_begin/end makes process__kill() wait for us to finish first
     * (same pattern as audio__play() in core/audio/audio.c). */
    if (!process_registry__operation_begin()) return false;
    storage__lock();
    struct stat path_stat;
    bool created =
        s_ready && ((stat(path, &path_stat) == 0 && S_ISDIR(path_stat.st_mode)) || mkdir(path, 0775) == 0);
    storage__unlock();
    process_registry__operation_end();
    return created;
}

bool storage__is_sd_path(const char *path) {
    size_t mount_length = strlen(STORAGE__SD_MOUNT_PATH);
    return path != NULL && strncmp(path, STORAGE__SD_MOUNT_PATH, mount_length) == 0 &&
           (path[mount_length] == '\0' || path[mount_length] == '/');
}

const char *storage__usb_mount_path(unsigned slot) { return s_usb_mount_paths[slot]; }

static int storage__usb_slot(const char *path) {
    if (path == NULL) return -1;
    for (int i = 0; i < STORAGE__USB_DRIVE_COUNT; ++i) {
        const char *mount = s_usb_mount_paths[i];
        size_t length = strlen(mount);
        if (strncmp(path, mount, length) == 0 && (path[length] == '\0' || path[length] == '/')) return i;
    }
    return -1;
}

bool storage__is_usb_path(const char *path) { return storage__usb_slot(path) >= 0; }

/* Each USB slot has its own volume, so rename cannot cross between drives. */
static int storage__volume(const char *path) {
    if (storage__is_sd_path(path)) return 1;
    int usb = storage__usb_slot(path);
    return usb < 0 ? 0 : usb + 2;
}

static bool storage__is_ready(const char *path) {
    if (path == NULL) return false;
    if (storage__is_sd_path(path)) return s_sd_ready;
    int usb = storage__usb_slot(path);
    if (usb >= 0) return s_usb[usb].ready;
    if (storage__extra_mount_index_for_path_locked(path) >= 0) return true;
    return s_ready;
}

static int storage__extra_mount_find_by_label_locked(const char *label) {
    if (label == NULL) return -1;
    for (int i = 0; i < (int)BRUCE_PARTITION_MAX_ENTRIES; ++i) {
        if (s_extra_mounts[i].in_use && strcmp(s_extra_mounts[i].label, label) == 0) return i;
    }
    return -1;
}

static int storage__extra_mount_find_by_point_locked(const char *mount_point) {
    if (mount_point == NULL) return -1;
    for (int i = 0; i < (int)BRUCE_PARTITION_MAX_ENTRIES; ++i) {
        if (s_extra_mounts[i].in_use && strcmp(s_extra_mounts[i].mount_point, mount_point) == 0) return i;
    }
    return -1;
}

/* Longest-prefix match at a path-component boundary, mirroring
 * storage__is_sd_path()'s rule so a path under an extra mount is recognized
 * the same way one under /sdcard is. */
static int storage__extra_mount_index_for_path_locked(const char *path) {
    if (path == NULL) return -1;
    for (int i = 0; i < (int)BRUCE_PARTITION_MAX_ENTRIES; ++i) {
        if (!s_extra_mounts[i].in_use) continue;
        size_t mount_length = strlen(s_extra_mounts[i].mount_point);
        if (strncmp(path, s_extra_mounts[i].mount_point, mount_length) == 0 &&
            (path[mount_length] == '\0' || path[mount_length] == '/')) {
            return i;
        }
    }
    return -1;
}

static bool storage__read_file_locked(const char *path, char **data, size_t *size) {
    if (data == NULL || size == NULL || !storage__is_ready(path)) return false;
    *data = NULL;
    *size = 0;
    FILE *file = fopen(path, "rb");
    if (file == NULL || fseek(file, 0, SEEK_END) != 0) {
        if (file != NULL) fclose(file);
        return false;
    }
    long length = ftell(file);
    if (length < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }
    char *buffer = malloc((size_t)length + 1);
    if (buffer == NULL) {
        fclose(file);
        return false;
    }
    size_t read = fread(buffer, 1, (size_t)length, file);
    fclose(file);
    if (read != (size_t)length) {
        free(buffer);
        return false;
    }
    buffer[length] = '\0';
    *data = buffer;
    *size = (size_t)length;
    return true;
}

static bool storage__write_file_atomic_locked(const char *path, const void *data, size_t size) {
    char temporary_path[STORAGE__PATH_MAX];
    if ((data == NULL && size != 0) || !storage__is_ready(path) ||
        snprintf(temporary_path, sizeof(temporary_path), "%s.tmp", path) >= (int)sizeof(temporary_path))
        return false;
    FILE *file = fopen(temporary_path, "wb");
    if (file == NULL) return false;
    const void *content = data != NULL ? data : "";
    bool written = fwrite(content, 1, size, file) == size && fflush(file) == 0;
    fclose(file);
    if (!written) {
        remove(temporary_path);
        return false;
    }
    remove(path);
    if (rename(temporary_path, path) != 0) {
        remove(temporary_path);
        return false;
    }
    return true;
}

/* Relative public paths are in the caller's appdata folder (see
 * core_sdk/appdata.h) and need no `storage` permission; *path then points at
 * a heap copy in *out_owned, which the caller frees. Absolute paths are used
 * as they are, so the common case adds nothing to deep call stacks. */
static bruce_result_t storage__resolve_public(const char **path, char **out_owned) {
    *out_owned = NULL;
    if (*path != NULL && (*path)[0] == '/') return permission__check(BRUCE_PERMISSION_STORAGE);
    bruce_result_t result = appdata__resolve(*path, out_owned);
    if (result == BRUCE_OK) *path = *out_owned;
    return result;
}

bool storage__exists_internal(const char *path) {
    storage__lock();
    struct stat path_stat;
    bool exists = storage__is_ready(path) && stat(path, &path_stat) == 0;
    storage__unlock();
    return exists;
}

static bruce_result_t storage__exists_at(const char *path, bool *out_exists) {
    if (out_exists == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    *out_exists = false;
    if (!storage__is_valid_public_path(path)) return BRUCE_ERR_INVALID_PATH;
    if (storage__is_protected_path(path)) return BRUCE_ERR_PERMISSION;

    storage__lock();
    if (!storage__is_ready(path)) {
        storage__unlock();
        return BRUCE_ERR_INVALID_STATE;
    }
    struct stat path_stat;
    int status = stat(path, &path_stat);
    if (status == 0) *out_exists = true;
    bruce_result_t result = status == 0 || errno == ENOENT ? BRUCE_OK : BRUCE_ERR_IO;
    storage__unlock();
    return result;
}

bool storage__read_file(const char *path, char **data, size_t *size) {
    storage__lock();
    bool read = storage__read_file_locked(path, data, size);
    storage__unlock();
    return read;
}

bool storage__write_file_atomic(const char *path, const void *data, size_t size) {
    storage__lock();
    bool written = storage__write_file_atomic_locked(path, data, size);
    storage__unlock();
    return written;
}

bool storage__remove_internal(const char *path) {
    storage__lock();
    struct stat path_stat;
    bool removed = storage__is_ready(path) && stat(path, &path_stat) == 0 &&
                   (S_ISDIR(path_stat.st_mode) ? rmdir(path) : remove(path)) == 0;
    storage__unlock();
    return removed;
}

bool storage__rename_internal(const char *from, const char *to) {
    storage__lock();
    bool renamed = storage__is_ready(from) && storage__is_ready(to) &&
                   storage__volume(from) == storage__volume(to) && rename(from, to) == 0;
    storage__unlock();
    return renamed;
}

bool storage__get_usage_internal(const char *path, size_t *total_bytes, size_t *used_bytes) {
    storage__lock();
    bool known = false;
    if (total_bytes != NULL && used_bytes != NULL && path != NULL) {
        int extra_index = storage__extra_mount_index_for_path_locked(path);
        int usb = storage__usb_slot(path);
        if (storage__is_sd_path(path) && s_sd_ready) {
            uint64_t total = 0;
            uint64_t free_bytes = 0;
            if (esp_vfs_fat_info(STORAGE__SD_MOUNT_PATH, &total, &free_bytes) == ESP_OK) {
                *total_bytes = (size_t)total;
                *used_bytes = (size_t)(total - free_bytes);
                known = true;
            }
        } else if (usb >= 0) {
            uint64_t total = 0;
            uint64_t free_bytes = 0;
            if (s_usb[usb].ready && esp_vfs_fat_info(s_usb_mount_paths[usb], &total, &free_bytes) == ESP_OK) {
                *total_bytes = (size_t)total;
                *used_bytes = (size_t)(total - free_bytes);
                known = true;
            }
        } else if (extra_index >= 0) {
            known = esp_littlefs_info(s_extra_mounts[extra_index].label, total_bytes, used_bytes) == ESP_OK;
        } else if (!storage__is_sd_path(path) && s_ready) {
            known = esp_littlefs_partition_info(s_littlefs_partition, total_bytes, used_bytes) == ESP_OK;
        }
    }
    storage__unlock();
    return known;
}

#define STORAGE__TREE_MAX_DEPTH 8

typedef bruce_result_t (*storage__tree_visit_t)(const char *path, bool directory, void *context);

/* Calls visit for every entry under `path`, children before their directory.
 * Caller must hold the lock. */
static bruce_result_t
storage__tree_walk_locked(const char *path, int depth, storage__tree_visit_t visit, void *context) {
    if (depth > STORAGE__TREE_MAX_DEPTH) return BRUCE_ERR_RESOURCE_LIMIT;
    DIR *dir = opendir(path);
    if (dir == NULL) return errno == ENOENT ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_IO;
    bruce_result_t result = BRUCE_OK;
    struct dirent *entry;
    while (result == BRUCE_OK && (entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        char child[STORAGE__PATH_MAX];
        if (snprintf(child, sizeof(child), "%s/%s", path, entry->d_name) >= (int)sizeof(child)) {
            result = BRUCE_ERR_INVALID_PATH;
            break;
        }
        struct stat child_stat;
        if (stat(child, &child_stat) != 0) {
            result = BRUCE_ERR_IO;
        } else if (S_ISDIR(child_stat.st_mode)) {
            result = storage__tree_walk_locked(child, depth + 1, visit, context);
            if (result == BRUCE_OK) result = visit(child, true, context);
        } else {
            result = visit(child, false, context);
        }
    }
    closedir(dir);
    return result;
}

static bruce_result_t storage__tree_size_visit(const char *path, bool directory, void *context) {
    struct stat path_stat;
    if (!directory && stat(path, &path_stat) == 0) *(size_t *)context += (size_t)path_stat.st_size;
    return BRUCE_OK;
}

bruce_result_t storage__tree_size_internal(const char *path, size_t *out_bytes) {
    if (path == NULL || out_bytes == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    *out_bytes = 0;
    storage__lock();
    bruce_result_t result = storage__is_ready(path)
                                ? storage__tree_walk_locked(path, 0, storage__tree_size_visit, out_bytes)
                                : BRUCE_ERR_INVALID_STATE;
    storage__unlock();
    return result == BRUCE_ERR_NOT_FOUND ? BRUCE_OK : result;
}

static bruce_result_t storage__tree_remove_visit(const char *path, bool directory, void *context) {
    (void)context;
    return (directory ? rmdir(path) : remove(path)) == 0 ? BRUCE_OK : BRUCE_ERR_IO;
}

bruce_result_t storage__tree_remove_internal(const char *path) {
    if (path == NULL || path[0] != '/' || path[1] == '\0') return BRUCE_ERR_INVALID_PATH;
    if (!process_registry__operation_begin()) return BRUCE_ERR_INVALID_STATE;
    storage__lock();
    bruce_result_t result = BRUCE_ERR_INVALID_STATE;
    if (storage__is_ready(path)) {
        result = storage__tree_walk_locked(path, 0, storage__tree_remove_visit, NULL);
        if (result == BRUCE_OK && rmdir(path) != 0) result = BRUCE_ERR_IO;
    }
    storage__unlock();
    process_registry__operation_end();
    return result == BRUCE_ERR_NOT_FOUND ? BRUCE_OK : result;
}

static bool storage__copy_file_locked(const char *from, const char *to) {
    FILE *source = fopen(from, "rb");
    if (source == NULL) return false;
    FILE *target = fopen(to, "wb");
    if (target == NULL) {
        fclose(source);
        return false;
    }
    char buffer[1024];
    size_t length;
    bool copied = true;
    while (copied && (length = fread(buffer, 1, sizeof(buffer), source)) > 0) {
        copied = fwrite(buffer, 1, length, target) == length;
    }
    copied = copied && !ferror(source);
    fclose(source);
    if (fclose(target) != 0) copied = false;
    return copied;
}

static bruce_result_t storage__tree_copy_locked(const char *from, const char *to, int depth) {
    if (depth > STORAGE__TREE_MAX_DEPTH) return BRUCE_ERR_RESOURCE_LIMIT;
    struct stat path_stat;
    if (stat(to, &path_stat) != 0 && mkdir(to, 0775) != 0) return BRUCE_ERR_IO;
    DIR *dir = opendir(from);
    if (dir == NULL) return errno == ENOENT ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_IO;
    bruce_result_t result = BRUCE_OK;
    struct dirent *entry;
    while (result == BRUCE_OK && (entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        char source[STORAGE__PATH_MAX];
        char target[STORAGE__PATH_MAX];
        if (snprintf(source, sizeof(source), "%s/%s", from, entry->d_name) >= (int)sizeof(source) ||
            snprintf(target, sizeof(target), "%s/%s", to, entry->d_name) >= (int)sizeof(target)) {
            result = BRUCE_ERR_INVALID_PATH;
        } else if (stat(source, &path_stat) != 0) {
            result = BRUCE_ERR_IO;
        } else if (S_ISDIR(path_stat.st_mode)) {
            result = storage__tree_copy_locked(source, target, depth + 1);
        } else if (!storage__copy_file_locked(source, target)) {
            result = BRUCE_ERR_IO;
        }
    }
    closedir(dir);
    return result;
}

bruce_result_t storage__tree_copy_internal(const char *from, const char *to) {
    if (from == NULL || to == NULL || from[0] != '/' || to[0] != '/') return BRUCE_ERR_INVALID_PATH;
    if (!process_registry__operation_begin()) return BRUCE_ERR_INVALID_STATE;
    storage__lock();
    bruce_result_t result = storage__is_ready(from) && storage__is_ready(to)
                                ? storage__tree_copy_locked(from, to, 0)
                                : BRUCE_ERR_INVALID_STATE;
    storage__unlock();
    process_registry__operation_end();
    return result;
}

#if CONFIG_BRUCE_SD_NATIVE
static sdmmc_slot_config_t storage__sdmmc_slot(const storage__sd_config_t *config) {
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = config->clk_gpio;
    slot.cmd = config->cmd_gpio;
    slot.d0 = config->d0_gpio;
    slot.d1 = config->d1_gpio;
    slot.d2 = config->d2_gpio;
    slot.d3 = config->d3_gpio;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    return slot;
}
#endif

static sdmmc_host_t storage__sd_host_config(int host_id) {
#if CONFIG_BRUCE_SD_NATIVE
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
#else
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
#if CONFIG_BRUCE_SD_ENABLED
    host.max_freq_khz = CONFIG_BRUCE_SD_SPI_FREQ_KHZ;
#endif
#endif
    host.slot = host_id;
    return host;
}

bool storage__sd_mount(const storage__sd_config_t *config) {
    if (config == NULL || config->cmd_gpio < 0 || config->d0_gpio < 0 || config->clk_gpio < 0 ||
        config->d3_gpio < 0)
        return false;
#if CONFIG_BRUCE_SD_NATIVE
    if (config->d1_gpio < 0 || config->d2_gpio < 0) return false;
#endif
    storage__lock();
    if (s_sd_ready || s_sd_lent) {
        bool ready = s_sd_ready;
        storage__unlock();
        return ready;
    }
    esp_err_t err;
#if !CONFIG_BRUCE_SD_NATIVE
    spi_bus_config_t bus = {
        .mosi_io_num = config->cmd_gpio,
        .miso_io_num = config->d0_gpio,
        .sclk_io_num = config->clk_gpio,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };
    /* The display or the board's HAL bus may already own the host. */
    err = spi_bus_get_attr(config->host) != NULL ? ESP_ERR_INVALID_STATE
                                                : spi_bus_initialize(config->host, &bus, SPI_DMA_CH_AUTO);
    s_sd_bus_owned = err == ESP_OK;
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "could not initialize SD SPI bus: %s", esp_err_to_name(err));
        storage__unlock();
        return false;
    }
#endif
    sdmmc_host_t host = storage__sd_host_config(config->host);
    bool mount_directory_created = false;
    if (!storage__ensure_mount_directory_locked(STORAGE__SD_MOUNT_PATH, &mount_directory_created)) {
        if (s_sd_bus_owned) spi_bus_free(config->host);
        s_sd_bus_owned = false;
        storage__unlock();
        return false;
    }
    esp_vfs_fat_mount_config_t mount = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,
    };
#if CONFIG_BRUCE_SD_NATIVE
    const sdmmc_slot_config_t slot = storage__sdmmc_slot(config);
    err = esp_vfs_fat_sdmmc_mount(STORAGE__SD_MOUNT_PATH, &host, &slot, &mount, &s_sd_card);
#else
    sdspi_device_config_t device = SDSPI_DEVICE_CONFIG_DEFAULT();
    device.gpio_cs = config->d3_gpio;
    device.host_id = host.slot;
    err = esp_vfs_fat_sdspi_mount(STORAGE__SD_MOUNT_PATH, &host, &device, &mount, &s_sd_card);
#endif
    if (err != ESP_OK) {
        if (s_sd_bus_owned) spi_bus_free(config->host);
        s_sd_bus_owned = false;
        if (mount_directory_created) (void)rmdir(STORAGE__SD_MOUNT_PATH);
        ESP_LOGW(TAG, "could not mount SD card: %s", esp_err_to_name(err));
        storage__unlock();
        return false;
    }
    s_sd_host = config->host;
    s_sd_config = *config;
    s_sd_ready = true;
    ESP_LOGI(
        TAG,
        "mounted SD card at %s (%llu bytes, %s at %d kHz)",
        STORAGE__SD_MOUNT_PATH,
        (unsigned long long)s_sd_card->csd.capacity * s_sd_card->csd.sector_size,
        (host.flags & SDMMC_HOST_FLAG_SPI) ? "SDSPI" : "SDMMC", s_sd_card->real_freq_khz
    );
    storage__unlock();
    return true;
}

bruce_result_t storage__sd_unmount(void) {
    storage__lock();
    if (!s_sd_ready) {
        storage__unlock();
        return BRUCE_ERR_INVALID_STATE;
    }
    if (storage__has_open_sd_files_locked()) {
        storage__unlock();
        return BRUCE_ERR_BUSY;
    }
    if (esp_vfs_fat_sdcard_unmount(STORAGE__SD_MOUNT_PATH, s_sd_card) != ESP_OK) {
        storage__unlock();
        return BRUCE_ERR_IO;
    }
    if (s_sd_bus_owned) spi_bus_free(s_sd_host);
    s_sd_card = NULL;
    s_sd_ready = false;
    s_sd_bus_owned = false;
    storage__unlock();
    return BRUCE_OK;
}

static esp_err_t storage__sd_init_raw(sdmmc_card_t *card) {
    sdmmc_host_t host = storage__sd_host_config(s_sd_config.host);
#if CONFIG_BRUCE_SD_NATIVE
    const sdmmc_slot_config_t slot = storage__sdmmc_slot(&s_sd_config);
    esp_err_t err = sdmmc_host_init();
    if (err == ESP_OK) err = sdmmc_host_init_slot(host.slot, &slot);
    if (err == ESP_OK) {
        err = sdmmc_card_init(&host, card);
        if (err != ESP_OK) (void)sdmmc_host_deinit_slot(host.slot);
    }
#else
    sdspi_device_config_t device = SDSPI_DEVICE_CONFIG_DEFAULT();
    device.gpio_cs = s_sd_config.d3_gpio;
    device.host_id = s_sd_config.host;
    sdspi_dev_handle_t handle = -1;
    esp_err_t err = sdspi_host_init_device(&device, &handle);
    if (err == ESP_OK) {
        host.slot = handle;
        err = sdmmc_card_init(&host, card);
        if (err != ESP_OK) (void)sdspi_host_remove_device(handle);
    }
#endif
    return err;
}

bruce_result_t storage__sd_lend(sdmmc_card_t **out_card) {
    if (out_card == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    *out_card = NULL;
    storage__lock();
    if (!s_sd_ready) {
        storage__unlock();
        return BRUCE_ERR_NOT_FOUND;
    }
    if (storage__has_open_sd_files_locked()) {
        storage__unlock();
        return BRUCE_ERR_BUSY;
    }
    /* Unmounting also drops the card's SPI device or its native SDMMC slot. */
    if (esp_vfs_fat_sdcard_unmount(STORAGE__SD_MOUNT_PATH, s_sd_card) != ESP_OK) {
        storage__unlock();
        return BRUCE_ERR_IO;
    }
    s_sd_card = NULL;
    s_sd_ready = false;
    sdmmc_card_t *card = calloc(1, sizeof(*card));
    esp_err_t err = card != NULL ? storage__sd_init_raw(card) : ESP_ERR_NO_MEM;
    if (err != ESP_OK) {
        free(card);
        ESP_LOGW(TAG, "could not lend the SD card: %s", esp_err_to_name(err));
        bool owned = s_sd_bus_owned;
        s_sd_bus_owned = false;
        storage__unlock();
        /* Back to how it was; the bus is still up, so ownership is restored by hand. */
        if (storage__sd_mount(&s_sd_config) && owned) {
            storage__lock();
            s_sd_bus_owned = true;
            storage__unlock();
        }
        return err == ESP_ERR_NO_MEM ? BRUCE_ERR_NO_MEMORY : BRUCE_ERR_IO;
    }
    s_sd_card = card;
    s_sd_lent = true;
    *out_card = card;
    storage__unlock();
    return BRUCE_OK;
}

bool storage__sd_reclaim(void) {
    storage__lock();
    if (!s_sd_lent) {
        bool ready = s_sd_ready;
        storage__unlock();
        return ready;
    }
#if CONFIG_BRUCE_SD_NATIVE
    if (sdmmc_host_deinit_slot(s_sd_card->host.slot) != ESP_OK) {
        storage__unlock();
        return false;
    }
#else
    (void)sdspi_host_remove_device(s_sd_card->host.slot);
#endif
    free(s_sd_card);
    s_sd_card = NULL;
    s_sd_lent = false;
    bool owned = s_sd_bus_owned;
    s_sd_bus_owned = false;
    storage__unlock();
    /* An SPI bus stays up across the loan, so the mount won't take ownership. */
    bool mounted = storage__sd_mount(&s_sd_config);
    storage__lock();
    if (mounted) {
        s_sd_bus_owned = owned;
    } else if (owned) {
        spi_bus_free(s_sd_config.host);
    }
    storage__unlock();
    return mounted;
}

bool storage__is_mount_point(const char *path) {
    if (path == NULL) return false;
    storage__lock();
    int usb = storage__usb_slot(path);
    bool found = strcmp(path, STORAGE__SD_MOUNT_PATH) == 0 || (usb >= 0 && strcmp(path, s_usb_mount_paths[usb]) == 0) ||
                 storage__extra_mount_find_by_point_locked(path) >= 0;
    storage__unlock();
    return found;
}

bool storage__usb_prepare(unsigned slot) {
    storage__lock();
    bool ready = s_ready && storage__ensure_mount_directory_locked(s_usb_mount_paths[slot], NULL);
    storage__unlock();
    return ready;
}

void storage__usb_attached(unsigned slot, uint64_t capacity) {
    storage__lock();
    s_usb[slot].capacity = capacity;
    s_usb[slot].ready = true;
    storage__unlock();
}

void storage__usb_unmounted(unsigned slot) {
    storage__lock();
    if (s_ready && !s_usb[slot].ready) (void)rmdir(s_usb_mount_paths[slot]);
    storage__unlock();
}

bool storage__get_usb_capacity(unsigned slot, uint64_t *out_size) {
    storage__lock();
    bool ready = s_usb[slot].ready;
    if (ready && out_size != NULL) *out_size = s_usb[slot].capacity;
    storage__unlock();
    return ready;
}

bool storage__sd_is_ready(void) {
    storage__lock();
    bool ready = s_sd_ready;
    storage__unlock();
    return ready;
}

bool storage__get_sd_capacity(uint64_t *out_size) {
    if (out_size == NULL) return false;
    storage__lock();
    bool ready = s_sd_ready && s_sd_card != NULL;
    if (ready) *out_size = (uint64_t)s_sd_card->csd.capacity * s_sd_card->csd.sector_size;
    storage__unlock();
    return ready;
}

bool storage__is_internal_partition_mounted(const char *label) {
    storage__lock();
    bool mounted = (s_ready && s_littlefs_partition != NULL && label != NULL &&
                    strcmp(s_littlefs_partition->label, label) == 0) ||
                   storage__extra_mount_find_by_label_locked(label) >= 0;
    storage__unlock();
    return mounted;
}

bool storage__internal_mount_point(const char *label, char *out, size_t capacity) {
    if (label == NULL || out == NULL || capacity == 0) return false;
    storage__lock();
    const char *point = NULL;
    if (s_ready && s_littlefs_partition != NULL && strcmp(s_littlefs_partition->label, label) == 0) {
        point = "/";
    } else {
        int index = storage__extra_mount_find_by_label_locked(label);
        if (index >= 0) point = s_extra_mounts[index].mount_point;
    }
    if (point != NULL) snprintf(out, capacity, "%s", point);
    storage__unlock();
    return point != NULL;
}

/* core/partition_manager already formats a newly-created entry the boot it
 * first registers it (see partition_manager__register_and_apply()), so the
 * mount below normally just succeeds; the erased-metadata fallback mirrors
 * storage__mount_internal()'s and only matters if that format was missed. */
bruce_result_t storage__mount_partition(const char *label, const char *mount_point) {
    if (label == NULL || mount_point == NULL || mount_point[0] != '/') return BRUCE_ERR_INVALID_ARGUMENT;
    size_t mount_point_length = strlen(mount_point);
    if (mount_point_length >= STORAGE__PATH_MAX) return BRUCE_ERR_INVALID_ARGUMENT;

    storage__lock();
    if (!s_ready) {
        storage__unlock();
        return BRUCE_ERR_INVALID_STATE;
    }
    bool label_taken = (s_littlefs_partition != NULL && strcmp(s_littlefs_partition->label, label) == 0) ||
                       storage__extra_mount_find_by_label_locked(label) >= 0;
    bool point_taken = strcmp(mount_point, "/") == 0 || storage__is_sd_path(mount_point) ||
                       storage__is_usb_path(mount_point) ||
                       storage__extra_mount_find_by_point_locked(mount_point) >= 0;
    if (label_taken || point_taken) {
        storage__unlock();
        return BRUCE_ERR_ALREADY_EXISTS;
    }
    int slot = -1;
    for (int i = 0; i < (int)BRUCE_PARTITION_MAX_ENTRIES; ++i) {
        if (!s_extra_mounts[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        storage__unlock();
        return BRUCE_ERR_RESOURCE_LIMIT;
    }

    const esp_partition_t *partition =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_LITTLEFS, label);
    if (partition == NULL) {
        storage__unlock();
        return BRUCE_ERR_NOT_FOUND;
    }

    /* Copied before touching the VFS so a failed allocation never leaves a
     * mount registered with nothing in s_extra_mounts to unregister it. */
    char *label_copy = storage__strdup(label);
    char *mount_point_copy = label_copy != NULL ? storage__strdup(mount_point) : NULL;
    if (label_copy == NULL || mount_point_copy == NULL) {
        free(label_copy);
        free(mount_point_copy);
        storage__unlock();
        return BRUCE_ERR_NO_MEMORY;
    }

    bool mount_directory_created = false;
    if (!storage__ensure_mount_directory_locked(mount_point, &mount_directory_created)) {
        free(label_copy);
        free(mount_point_copy);
        storage__unlock();
        return BRUCE_ERR_INVALID_PATH;
    }

    const esp_vfs_littlefs_conf_t config = {
        .base_path = mount_point,
        .partition_label = NULL,
        .partition = partition,
        .format_if_mount_failed = false,
        .grow_on_mount = true,
    };
    esp_err_t err = esp_vfs_littlefs_register(&config);
    if (err != ESP_OK && storage__littlefs_metadata_erased(partition)) {
        ESP_LOGI(TAG, "formatting empty partition '%s'", label);
        err = esp_littlefs_format_partition(partition);
        if (err == ESP_OK) err = esp_vfs_littlefs_register(&config);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "could not mount '%s' at %s: %s", label, mount_point, esp_err_to_name(err));
        if (mount_directory_created) (void)rmdir(mount_point);
        free(label_copy);
        free(mount_point_copy);
        storage__unlock();
        return BRUCE_ERR_IO;
    }

    s_extra_mounts[slot].in_use = true;
    s_extra_mounts[slot].label = label_copy;
    s_extra_mounts[slot].mount_point = mount_point_copy;
    storage__unlock();
    return BRUCE_OK;
}

bruce_result_t storage__unmount_partition(const char *label_or_mount_point) {
    if (label_or_mount_point == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    storage__lock();
    int index = storage__extra_mount_find_by_label_locked(label_or_mount_point);
    if (index < 0) index = storage__extra_mount_find_by_point_locked(label_or_mount_point);
    if (index < 0) {
        storage__unlock();
        return BRUCE_ERR_NOT_FOUND;
    }
    if (storage__extra_mount_has_open_files_locked(index)) {
        storage__unlock();
        return BRUCE_ERR_BUSY;
    }
    esp_err_t err = esp_vfs_littlefs_unregister(s_extra_mounts[index].label);
    if (err != ESP_OK) {
        storage__unlock();
        return BRUCE_ERR_IO;
    }
    free(s_extra_mounts[index].label);
    free(s_extra_mounts[index].mount_point);
    s_extra_mounts[index].label = NULL;
    s_extra_mounts[index].mount_point = NULL;
    s_extra_mounts[index].in_use = false;
    storage__unlock();
    return BRUCE_OK;
}

void storage__free(void *data) { free(data); }

/* ------------------------------------------------------------------------ */
/* A5: process-owned opaque file handles (core_sdk/storage.h)                  */
/* ------------------------------------------------------------------------ */

#define STORAGE__MAX_OPEN_FILES 16

typedef struct {
    bool in_use;
    bool sd;
    int usb;
    int extra_mount; /* Index into s_extra_mounts, or -1 when not under one. */
    int fd;
    bruce_file_id_t id;
    bruce_resource_id_t resource_id;
    bruce_process_id_t owner;
    TaskHandle_t service_owner;
} storage__file_slot_t;

static storage__file_slot_t s_open_files[STORAGE__MAX_OPEN_FILES];
static uint32_t s_next_file_id = 1;

bruce_result_t storage__usb_detached(unsigned slot, bool force) {
    storage__lock();
    for (size_t i = 0; i < STORAGE__MAX_OPEN_FILES; ++i) {
        storage__file_slot_t *file = &s_open_files[i];
        if (!file->in_use || file->usb != (int)slot || file->fd < 0) continue;
        if (!force) {
            storage__unlock();
            return BRUCE_ERR_BUSY;
        }
        close(file->fd);
        file->fd = -1;
    }
    s_usb[slot].ready = false;
    s_usb[slot].capacity = 0;
    storage__unlock();
    return BRUCE_OK;
}

static bool storage__has_open_sd_files_locked(void) {
    for (int i = 0; i < STORAGE__MAX_OPEN_FILES; ++i) {
        if (s_open_files[i].in_use && s_open_files[i].sd) return true;
    }
    return false;
}

static bool storage__extra_mount_has_open_files_locked(int index) {
    for (int i = 0; i < STORAGE__MAX_OPEN_FILES; ++i) {
        if (s_open_files[i].in_use && s_open_files[i].extra_mount == index) return true;
    }
    return false;
}

/* The permission store and its atomic-write sibling are not accessible through
 * the public storage API. Everything else mounted (LittleFS or SD), including
 * the user-editable Bruce configuration, is reachable by a storage-granted
 * caller. Core still reads/writes the permission store directly through
 * storage__read_file()/storage__write_file_atomic() above. */
static bool storage__is_protected_path(const char *path) {
    static const char *const protected_paths[] = {
        "/config/permissions.json",
        "/config/permissions.json.tmp",
    };
    if (path == NULL) return false;
    for (size_t i = 0; i < sizeof(protected_paths) / sizeof(protected_paths[0]); ++i) {
        if (strcmp(path, protected_paths[i]) == 0) return true;
    }
    return false;
}

static bool storage__is_valid_public_path(const char *path) {
    if (path == NULL || path[0] != '/' || strlen(path) >= BRUCE_STORAGE_PATH_MAX) return false;
    const char *component = path + 1;
    while (*component != '\0') {
        const char *end = strchr(component, '/');
        size_t length = end != NULL ? (size_t)(end - component) : strlen(component);
        if (length == 0 || (length == 1 && component[0] == '.') ||
            (length == 2 && component[0] == '.' && component[1] == '.')) {
            return false;
        }
        if (end == NULL) break;
        component = end + 1;
    }
    return true;
}

/* Caller must hold s_storage_mutex. */
static int storage__find_open_slot_locked(bruce_file_id_t file) {
    if (file == BRUCE_FILE_ID_INVALID) return -1;
    for (int i = 0; i < STORAGE__MAX_OPEN_FILES; ++i) {
        if (s_open_files[i].in_use && s_open_files[i].id == file) return i;
    }
    return -1;
}

/* Core service tasks are not process-registry entries. Their handles remain
 * task-owned, but require explicit close rather than process-exit cleanup. */
static bool storage__file_owned_by_caller_locked(const storage__file_slot_t *slot) {
    bruce_process_id_t process = process__current_id();
    return slot->owner != BRUCE_PROCESS_ID_INVALID ? slot->owner == process
                                                   : slot->service_owner == xTaskGetCurrentTaskHandle();
}

/* Invoked by process_registry__* teardown if a process exits/is killed without
 * closing its own handles; runs while the process registry's own lock is held,
 * so it must not call back into process_registry__* itself (mirrors
 * memory__cleanup's rule in core/memory/memory.c). */
static void storage__file_cleanup(void *context) {
    storage__file_slot_t *slot = (storage__file_slot_t *)context;
    storage__lock();
    if (slot->in_use) {
        if (slot->fd >= 0) close(slot->fd);
        slot->in_use = false;
        slot->id = BRUCE_FILE_ID_INVALID;
    }
    storage__unlock();
}

static bruce_result_t storage__open_at(const char *path, uint32_t flags, bruce_file_id_t *out_file) {
    if (out_file == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    *out_file = BRUCE_FILE_ID_INVALID;

    if (!storage__is_valid_public_path(path)) return BRUCE_ERR_INVALID_PATH;
    if (storage__is_protected_path(path)) return BRUCE_ERR_PERMISSION;

    bool want_read = (flags & BRUCE_STORAGE_OPEN_READ) != 0;
    bool want_write = (flags & BRUCE_STORAGE_OPEN_WRITE) != 0;
    bool want_append = (flags & BRUCE_STORAGE_OPEN_APPEND) != 0;
    bool want_create = (flags & BRUCE_STORAGE_OPEN_CREATE) != 0;
    bool want_truncate = (flags & BRUCE_STORAGE_OPEN_TRUNCATE) != 0;
    if (!want_read && !want_write && !want_append) return BRUCE_ERR_INVALID_ARGUMENT;

    int posix_flags;
    if (want_append) {
        posix_flags = (want_read ? O_RDWR : O_WRONLY) | O_APPEND;
    } else if (want_read && want_write) {
        posix_flags = O_RDWR;
    } else if (want_write) {
        posix_flags = O_WRONLY;
    } else {
        posix_flags = O_RDONLY;
    }
    if (want_create) posix_flags |= O_CREAT;
    if (want_truncate) posix_flags |= O_TRUNC;

    storage__lock();
    if (!storage__is_ready(path)) {
        storage__unlock();
        return BRUCE_ERR_IO;
    }
    int slot_index = -1;
    for (int i = 0; i < STORAGE__MAX_OPEN_FILES; ++i) {
        if (!s_open_files[i].in_use) {
            slot_index = i;
            break;
        }
    }
    if (slot_index < 0) {
        storage__unlock();
        return BRUCE_ERR_RESOURCE_LIMIT;
    }
    /* Open USB files under the storage lock so detach cannot remove the
     * VFS while open() is using it. Register process resources outside it. */
    storage__file_slot_t *slot = &s_open_files[slot_index];
    slot->in_use = true;
    slot->sd = storage__is_sd_path(path);
    slot->usb = storage__usb_slot(path);
    slot->extra_mount = storage__extra_mount_index_for_path_locked(path);
    slot->id = BRUCE_FILE_ID_INVALID;
    int fd = -1;
    if (slot->usb >= 0) fd = open(path, posix_flags, 0644);
    slot->fd = fd;
    bool usb = slot->usb >= 0;
    if (usb && fd < 0) slot->in_use = false;
    storage__unlock();
    if (usb && fd < 0) return errno == ENOENT ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_IO;
    if (!usb) fd = open(path, posix_flags, 0644);
    if (fd < 0) {
        storage__lock();
        s_open_files[slot_index].in_use = false;
        storage__unlock();
        return errno == ENOENT ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_IO;
    }

    bruce_process_id_t owner = process__current_id();
    bruce_resource_id_t resource_id = BRUCE_RESOURCE_ID_INVALID;
    if (owner != BRUCE_PROCESS_ID_INVALID) {
        resource_id = process_registry__resource_register(storage__file_cleanup, &s_open_files[slot_index]);
    }
    if (owner != BRUCE_PROCESS_ID_INVALID && resource_id == BRUCE_RESOURCE_ID_INVALID) {
        storage__lock();
        int active_fd = usb ? slot->fd : fd;
        if (active_fd >= 0) close(active_fd);
        slot->in_use = false;
        storage__unlock();
        return BRUCE_ERR_RESOURCE_LIMIT;
    }

    storage__lock();
    if (!usb) slot->fd = fd;
    s_open_files[slot_index].resource_id = resource_id;
    s_open_files[slot_index].owner = owner;
    s_open_files[slot_index].service_owner =
        owner == BRUCE_PROCESS_ID_INVALID ? xTaskGetCurrentTaskHandle() : NULL;
    bruce_file_id_t id = s_next_file_id++;
    if (s_next_file_id == BRUCE_FILE_ID_INVALID) s_next_file_id = 1;
    s_open_files[slot_index].id = id;
    *out_file = id;
    storage__unlock();
    return BRUCE_OK;
}

bruce_result_t storage__read(bruce_file_id_t file, void *buffer, size_t capacity, size_t *out_size) {
    if (buffer == NULL || out_size == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    storage__lock();
    int slot_index = storage__find_open_slot_locked(file);
    if (slot_index < 0) {
        storage__unlock();
        return BRUCE_ERR_NOT_FOUND;
    }
    if (!storage__file_owned_by_caller_locked(&s_open_files[slot_index])) {
        storage__unlock();
        return BRUCE_ERR_PERMISSION;
    }
    ssize_t result = read(s_open_files[slot_index].fd, buffer, capacity);
    storage__unlock();
    if (result < 0) return BRUCE_ERR_IO;
    *out_size = (size_t)result;
    return BRUCE_OK;
}

bruce_result_t storage__write(bruce_file_id_t file, const void *buffer, size_t size, size_t *out_size) {
    if (out_size == NULL || (buffer == NULL && size != 0)) return BRUCE_ERR_INVALID_ARGUMENT;
    storage__lock();
    int slot_index = storage__find_open_slot_locked(file);
    if (slot_index < 0) {
        storage__unlock();
        return BRUCE_ERR_NOT_FOUND;
    }
    if (!storage__file_owned_by_caller_locked(&s_open_files[slot_index])) {
        storage__unlock();
        return BRUCE_ERR_PERMISSION;
    }
    ssize_t result = write(s_open_files[slot_index].fd, buffer, size);
    storage__unlock();
    if (result < 0) return BRUCE_ERR_IO;
    *out_size = (size_t)result;
    return BRUCE_OK;
}

bruce_result_t storage__seek(bruce_file_id_t file, int64_t offset, int whence, uint64_t *out_position) {
    if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END) return BRUCE_ERR_INVALID_ARGUMENT;
    storage__lock();
    int slot_index = storage__find_open_slot_locked(file);
    if (slot_index < 0) {
        storage__unlock();
        return BRUCE_ERR_NOT_FOUND;
    }
    if (!storage__file_owned_by_caller_locked(&s_open_files[slot_index])) {
        storage__unlock();
        return BRUCE_ERR_PERMISSION;
    }
    off_t result = lseek(s_open_files[slot_index].fd, (off_t)offset, whence);
    storage__unlock();
    if (result < 0) return BRUCE_ERR_IO;
    if (out_position != NULL) *out_position = (uint64_t)result;
    return BRUCE_OK;
}

bruce_result_t storage__truncate(bruce_file_id_t file, uint64_t length) {
    storage__lock();
    int slot_index = storage__find_open_slot_locked(file);
    if (slot_index < 0) {
        storage__unlock();
        return BRUCE_ERR_NOT_FOUND;
    }
    if (!storage__file_owned_by_caller_locked(&s_open_files[slot_index])) {
        storage__unlock();
        return BRUCE_ERR_PERMISSION;
    }
    int result = ftruncate(s_open_files[slot_index].fd, (off_t)length);
    storage__unlock();
    if (result < 0) return BRUCE_ERR_IO;
    return BRUCE_OK;
}

bruce_result_t storage__close(bruce_file_id_t file) {
    storage__lock();
    int slot_index = storage__find_open_slot_locked(file);
    if (slot_index < 0) {
        storage__unlock();
        return BRUCE_ERR_NOT_FOUND;
    }
    if (!storage__file_owned_by_caller_locked(&s_open_files[slot_index])) {
        storage__unlock();
        return BRUCE_ERR_PERMISSION;
    }
    int fd = s_open_files[slot_index].fd;
    bruce_resource_id_t resource_id = s_open_files[slot_index].resource_id;
    s_open_files[slot_index].fd = -1;
    s_open_files[slot_index].id = BRUCE_FILE_ID_INVALID;
    if (fd >= 0) close(fd);
    storage__unlock();

    /* Keep this slot reserved until its cleanup registration is removed. */
    if (resource_id != BRUCE_RESOURCE_ID_INVALID) process_registry__resource_release(resource_id);
    storage__lock();
    s_open_files[slot_index].in_use = false;
    storage__unlock();
    return BRUCE_OK;
}

static bruce_result_t
storage__list_at(const char *path, bruce_storage_entry_t *entries, size_t capacity, size_t *out_count) {
    if (out_count == NULL || !storage__is_valid_public_path(path) || (capacity != 0 && entries == NULL)) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }

    storage__lock();
    if (!storage__is_ready(path)) {
        storage__unlock();
        return BRUCE_ERR_IO;
    }
    DIR *dir = opendir(path);
    if (dir == NULL) {
        storage__unlock();
        return errno == ENOENT ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_IO;
    }

    size_t path_length = strlen(path);
    bool has_trailing_slash = path_length > 0 && path[path_length - 1] == '/';
    size_t written = 0;
    struct dirent *dir_entry;
    while ((dir_entry = readdir(dir)) != NULL) {
        if (strcmp(dir_entry->d_name, ".") == 0 || strcmp(dir_entry->d_name, "..") == 0) continue;

        char full_path[BRUCE_STORAGE_PATH_MAX];
        int printed = snprintf(
            full_path, sizeof(full_path), has_trailing_slash ? "%s%s" : "%s/%s", path, dir_entry->d_name
        );
        if (printed < 0 || (size_t)printed >= sizeof(full_path)) continue;
        if (storage__is_protected_path(full_path)) continue;

        struct stat entry_stat;
        if (stat(full_path, &entry_stat) != 0) continue;

        if (entries != NULL && written < capacity) {
            bruce_storage_entry_t *out = &entries[written];
            strncpy(out->name, dir_entry->d_name, BRUCE_STORAGE_NAME_MAX - 1);
            out->name[BRUCE_STORAGE_NAME_MAX - 1] = '\0';
            out->type =
                S_ISDIR(entry_stat.st_mode) ? BRUCE_STORAGE_ENTRY_DIRECTORY : BRUCE_STORAGE_ENTRY_FILE;
            out->size = (size_t)entry_stat.st_size;
        }
        ++written;
    }
    closedir(dir);
    *out_count = written;
    storage__unlock();
    return BRUCE_OK;
}

static bruce_result_t storage__mkdir_at(const char *path) {
    if (!storage__is_valid_public_path(path) || strcmp(path, "/") == 0) return BRUCE_ERR_INVALID_PATH;
    if (storage__is_protected_path(path)) return BRUCE_ERR_PERMISSION;

    storage__lock();
    bruce_result_t result = BRUCE_OK;
    struct stat path_stat;
    if (!storage__is_ready(path)) result = BRUCE_ERR_INVALID_STATE;
    else if (stat(path, &path_stat) == 0)
        result = S_ISDIR(path_stat.st_mode) ? BRUCE_OK : BRUCE_ERR_INVALID_PATH;
    else if (mkdir(path, 0775) != 0) result = errno == ENOENT ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_IO;
    storage__unlock();
    return result;
}

static bruce_result_t storage__remove_at(const char *path) {
    if (!storage__is_valid_public_path(path) || strcmp(path, "/") == 0) return BRUCE_ERR_INVALID_PATH;
    if (storage__is_protected_path(path)) return BRUCE_ERR_PERMISSION;

    storage__lock();
    if (!storage__is_ready(path)) {
        storage__unlock();
        return BRUCE_ERR_INVALID_STATE;
    }
    struct stat path_stat;
    if (stat(path, &path_stat) != 0) {
        storage__unlock();
        return errno == ENOENT ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_IO;
    }
    int removed = S_ISDIR(path_stat.st_mode) ? rmdir(path) : remove(path);
    bruce_result_t result = removed == 0 ? BRUCE_OK : errno == ENOTEMPTY ? BRUCE_ERR_BUSY : BRUCE_ERR_IO;
    storage__unlock();
    return result;
}

static bruce_result_t storage__rename_at(const char *from, const char *to) {
    if (!storage__is_valid_public_path(from) || !storage__is_valid_public_path(to) ||
        strcmp(from, "/") == 0 || strcmp(to, "/") == 0) {
        return BRUCE_ERR_INVALID_PATH;
    }
    if (storage__is_protected_path(from) || storage__is_protected_path(to)) return BRUCE_ERR_PERMISSION;
    if (storage__volume(from) != storage__volume(to)) return BRUCE_ERR_INVALID_ARGUMENT;

    storage__lock();
    bruce_result_t result = BRUCE_OK;
    struct stat path_stat;
    if (!storage__is_ready(from) || !storage__is_ready(to)) result = BRUCE_ERR_INVALID_STATE;
    else if (stat(from, &path_stat) != 0) result = errno == ENOENT ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_IO;
    else if (stat(to, &path_stat) == 0) result = BRUCE_ERR_ALREADY_EXISTS;
    else if (rename(from, to) != 0) result = errno == ENOENT ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_IO;
    storage__unlock();
    return result;
}

/* Streams `from`'s bytes into a freshly created `to`, going through the
 * public storage__open()/read()/write() API rather than a raw POSIX
 * copy - unlike storage__rename()'s rename(2), that works across mount
 * points (internal flash <-> SD), and it means an open handle on either
 * side is still process-owned and gets cleaned up automatically if the
 * calling process dies mid-copy, the same as any other open file. */
bruce_result_t storage__copy(const char *from, const char *to) {
    if (from == NULL || to == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (strcmp(from, to) == 0) return BRUCE_ERR_INVALID_ARGUMENT;

    /* storage__list() succeeding is this codebase's standing idiom for "path
     * is a directory" (clipboard__is_directory(), shell_builtins__cd()) -
     * opendir() on a plain file fails ENOTDIR -> BRUCE_ERR_IO, which is also
     * how a missing `from` (ENOENT -> BRUCE_ERR_NOT_FOUND) and permission
     * failures fall out below rather than being misread as "not a
     * directory". */
    size_t entry_count = 0;
    bruce_result_t result = storage__list(from, NULL, 0, &entry_count);
    if (result == BRUCE_OK) return BRUCE_ERR_UNSUPPORTED;
    if (result != BRUCE_ERR_IO) return result;

    bool exists = false;
    result = storage__exists(to, &exists);
    if (result != BRUCE_OK) return result;
    if (exists) return BRUCE_ERR_ALREADY_EXISTS;

    bruce_file_id_t src = BRUCE_FILE_ID_INVALID;
    result = storage__open(from, BRUCE_STORAGE_OPEN_READ, &src);
    if (result != BRUCE_OK) return result;
    bruce_file_id_t dst = BRUCE_FILE_ID_INVALID;
    result = storage__open(to, BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE, &dst);
    if (result != BRUCE_OK) {
        storage__close(src);
        return result;
    }

    unsigned char buffer[512];
    while (result == BRUCE_OK) {
        size_t read_size = 0;
        result = storage__read(src, buffer, sizeof(buffer), &read_size);
        if (result != BRUCE_OK || read_size == 0) break;
        size_t total_written = 0;
        while (total_written < read_size) {
            size_t written = 0;
            result = storage__write(dst, buffer + total_written, read_size - total_written, &written);
            if (result != BRUCE_OK) break;
            if (written == 0) {
                result = BRUCE_ERR_IO;
                break;
            }
            total_written += written;
        }
    }
    bruce_result_t close_src = storage__close(src);
    bruce_result_t close_dst = storage__close(dst);
    if (result != BRUCE_OK) return result;
    if (close_src != BRUCE_OK) return close_src;
    return close_dst;
}

static bruce_result_t storage__get_usage_at(const char *path, size_t *total_bytes, size_t *used_bytes) {
    if (!storage__is_valid_public_path(path) || total_bytes == NULL || used_bytes == NULL) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    return storage__get_usage_internal(path, total_bytes, used_bytes) ? BRUCE_OK : BRUCE_ERR_INVALID_STATE;
}

/* ---- Public entry points: resolve the path, then run the operation ---- */

bruce_result_t storage__exists(const char *path, bool *out_exists) {
    char *owned = NULL;
    bruce_result_t result = storage__resolve_public(&path, &owned);
    if (result == BRUCE_OK) result = storage__exists_at(path, out_exists);
    else if (out_exists != NULL) *out_exists = false;
    free(owned);
    return result;
}

bruce_result_t storage__open(const char *path, uint32_t flags, bruce_file_id_t *out_file) {
    char *owned = NULL;
    bruce_result_t result = storage__resolve_public(&path, &owned);
    if (result == BRUCE_OK) result = storage__open_at(path, flags, out_file);
    else if (out_file != NULL) *out_file = BRUCE_FILE_ID_INVALID;
    free(owned);
    return result;
}

bruce_result_t
storage__list(const char *path, bruce_storage_entry_t *entries, size_t capacity, size_t *out_count) {
    char *owned = NULL;
    bruce_result_t result = storage__resolve_public(&path, &owned);
    if (result == BRUCE_OK) result = storage__list_at(path, entries, capacity, out_count);
    free(owned);
    return result;
}

bruce_result_t storage__mkdir(const char *path) {
    char *owned = NULL;
    bruce_result_t result = storage__resolve_public(&path, &owned);
    if (result == BRUCE_OK) result = storage__mkdir_at(path);
    free(owned);
    return result;
}

bruce_result_t storage__remove(const char *path) {
    char *owned = NULL;
    bruce_result_t result = storage__resolve_public(&path, &owned);
    if (result == BRUCE_OK) result = storage__remove_at(path);
    free(owned);
    return result;
}

bruce_result_t storage__rename(const char *from, const char *to) {
    char *owned_from = NULL;
    char *owned_to = NULL;
    bruce_result_t result = storage__resolve_public(&from, &owned_from);
    if (result == BRUCE_OK) result = storage__resolve_public(&to, &owned_to);
    if (result == BRUCE_OK) result = storage__rename_at(from, to);
    free(owned_from);
    free(owned_to);
    return result;
}

bruce_result_t storage__get_usage(const char *path, size_t *total_bytes, size_t *used_bytes) {
    char *owned = NULL;
    bruce_result_t result = storage__resolve_public(&path, &owned);
    if (result == BRUCE_OK) result = storage__get_usage_at(path, total_bytes, used_bytes);
    free(owned);
    return result;
}
