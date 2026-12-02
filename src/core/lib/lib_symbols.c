/* What a library in /lib may import. tools/build_libs.py fails the build when
 * a library needs a name missing here. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_elf.h"
#include "esp_log.h"
#include "private/elf_symbol.h"
#include "sdkconfig.h"

#if defined(CONFIG_SOC_USB_OTG_SUPPORTED) && defined(CONFIG_TINYUSB_MSC_ENABLED)
/* The usb_storage library (core/usb/usb_storage_lib.h): USB Drive and MTP on
 * the firmware's TinyUSB, the SD card's FATFS and sectors, and files. */
#define LIB__USB_STORAGE 1
#include <assert.h>
#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "sdmmc_cmd.h"

/* Only their addresses are taken; the real prototypes are in FATFS's and
 * TinyUSB's private headers. */
extern void esp_vfs_fat_info(void);
extern void esp_vfs_fat_register(void);
extern void esp_vfs_fat_unregister_path(void);
extern void f_mkfs(void);
extern void f_mount(void);
extern void ff_diskio_get_drive(void);
extern void ff_diskio_get_pdrv_card(void);
extern void ff_diskio_register(void);
extern void ff_diskio_register_sdmmc(void);
extern void ff_memalloc(void);
extern void ff_memfree(void);
extern void ff_sdmmc_set_disk_status_check(void);
extern void dcd_event_handler(void);
extern void tinyusb_desc_serial_number_get(void);
extern void tud_control_status(void);
extern void tud_control_xfer(void);
extern void tud_speed_get(void);
extern void usbd_defer_func(void);
extern void usbd_edpt_busy(void);
extern void usbd_edpt_claim(void);
extern void usbd_edpt_clear_stall(void);
extern void usbd_edpt_open(void);
extern void usbd_edpt_stall(void);
extern void usbd_edpt_stalled(void);
extern void usbd_edpt_xfer(void);
extern void usbd_open_edpt_pair(void);
#endif

/* picolibc's getreent.c: newlib-style code reaches stdio's FILEs through it.
 * Parenthesised, since <sys/reent.h> also has a __getreent() macro. */
void *(__getreent)(void);
/* picolibc's errno.c, for newlib-style errno. */
int *(__errno)(void);

/* C++ operator new/delete for libraries written in C++ (ALAC). */
static void *lib__operator_new(size_t size) { return malloc(size); }

static void lib__operator_delete(void *pointer, size_t size) {
    (void)size;
    free(pointer);
}

const struct esp_elfsym g_bruce_lib_elfsyms[] = {
    {"_Znwj",   (void *)lib__operator_new   },
    {"_Znaj",   (void *)lib__operator_new   },
    {"_ZdlPvj", (void *)lib__operator_delete},
    {"_ZdlPv",  (void *)lib__operator_delete},
    {"_ZdaPv",  (void *)lib__operator_delete},
    ESP_ELFSYM_EXPORT(malloc),
    ESP_ELFSYM_EXPORT(calloc),
    ESP_ELFSYM_EXPORT(realloc),
    ESP_ELFSYM_EXPORT(free),
    ESP_ELFSYM_EXPORT(memcpy),
    ESP_ELFSYM_EXPORT(memmove),
    ESP_ELFSYM_EXPORT(memset),
    ESP_ELFSYM_EXPORT(memcmp),
    ESP_ELFSYM_EXPORT(memchr),
    ESP_ELFSYM_EXPORT(strlen),
    ESP_ELFSYM_EXPORT(strcmp),
    ESP_ELFSYM_EXPORT(strncmp),
    ESP_ELFSYM_EXPORT(strcpy),
    ESP_ELFSYM_EXPORT(strncpy),
    ESP_ELFSYM_EXPORT(strchr),
    ESP_ELFSYM_EXPORT(strrchr),
    ESP_ELFSYM_EXPORT(strstr),
    ESP_ELFSYM_EXPORT(__getreent),
    ESP_ELFSYM_EXPORT(__errno),
    ESP_ELFSYM_EXPORT(puts),
    ESP_ELFSYM_EXPORT(fprintf),
    ESP_ELFSYM_EXPORT(fwrite),
    ESP_ELFSYM_EXPORT(fclose),
    ESP_ELFSYM_EXPORT(printf),
    ESP_ELFSYM_EXPORT(snprintf),
    ESP_ELFSYM_EXPORT(vsnprintf),
    ESP_ELFSYM_EXPORT(qsort),
    ESP_ELFSYM_EXPORT(abort),
    ESP_ELFSYM_EXPORT(esp_log_timestamp),
    ESP_ELFSYM_EXPORT(esp_log_write),
    ESP_ELFSYM_EXPORT(esp_log_writev),
#if LIB__USB_STORAGE
    ESP_ELFSYM_EXPORT(esp_log),
    ESP_ELFSYM_EXPORT(esp_err_to_name),
    ESP_ELFSYM_EXPORT(__assert_func),
    ESP_ELFSYM_EXPORT(strcasecmp),
    ESP_ELFSYM_EXPORT(strdup),
    ESP_ELFSYM_EXPORT(strerror),
    ESP_ELFSYM_EXPORT(gmtime_r),
    ESP_ELFSYM_EXPORT(strftime),
    ESP_ELFSYM_EXPORT(heap_caps_calloc),
    ESP_ELFSYM_EXPORT(heap_caps_aligned_calloc),
    ESP_ELFSYM_EXPORT(heap_caps_free),
    ESP_ELFSYM_EXPORT(xPortEnterCriticalTimeout),
    ESP_ELFSYM_EXPORT(vPortExitCritical),
    ESP_ELFSYM_EXPORT(xQueueCreateMutex),
    ESP_ELFSYM_EXPORT(xQueueGenericSend),
    ESP_ELFSYM_EXPORT(xQueueSemaphoreTake),
    ESP_ELFSYM_EXPORT(vQueueDelete),
    ESP_ELFSYM_EXPORT(fopen),
    ESP_ELFSYM_EXPORT(fread),
    ESP_ELFSYM_EXPORT(fseek),
    ESP_ELFSYM_EXPORT(fflush),
    ESP_ELFSYM_EXPORT(stat),
    ESP_ELFSYM_EXPORT(mkdir),
    ESP_ELFSYM_EXPORT(rmdir),
    ESP_ELFSYM_EXPORT(rename),
    ESP_ELFSYM_EXPORT(unlink),
    ESP_ELFSYM_EXPORT(truncate),
    ESP_ELFSYM_EXPORT(opendir),
    ESP_ELFSYM_EXPORT(readdir),
    ESP_ELFSYM_EXPORT(closedir),
    ESP_ELFSYM_EXPORT(sdmmc_read_sectors),
    ESP_ELFSYM_EXPORT(sdmmc_write_sectors),
    ESP_ELFSYM_EXPORT(esp_vfs_fat_info),
    ESP_ELFSYM_EXPORT(esp_vfs_fat_register),
    ESP_ELFSYM_EXPORT(esp_vfs_fat_unregister_path),
    ESP_ELFSYM_EXPORT(f_mkfs),
    ESP_ELFSYM_EXPORT(f_mount),
    ESP_ELFSYM_EXPORT(ff_diskio_get_drive),
    ESP_ELFSYM_EXPORT(ff_diskio_get_pdrv_card),
    ESP_ELFSYM_EXPORT(ff_diskio_register),
    ESP_ELFSYM_EXPORT(ff_diskio_register_sdmmc),
    ESP_ELFSYM_EXPORT(ff_memalloc),
    ESP_ELFSYM_EXPORT(ff_memfree),
    ESP_ELFSYM_EXPORT(ff_sdmmc_set_disk_status_check),
    ESP_ELFSYM_EXPORT(dcd_event_handler),
    ESP_ELFSYM_EXPORT(tinyusb_desc_serial_number_get),
    ESP_ELFSYM_EXPORT(tud_control_status),
    ESP_ELFSYM_EXPORT(tud_control_xfer),
    ESP_ELFSYM_EXPORT(tud_speed_get),
    ESP_ELFSYM_EXPORT(usbd_defer_func),
    ESP_ELFSYM_EXPORT(usbd_edpt_busy),
    ESP_ELFSYM_EXPORT(usbd_edpt_claim),
    ESP_ELFSYM_EXPORT(usbd_edpt_clear_stall),
    ESP_ELFSYM_EXPORT(usbd_edpt_open),
    ESP_ELFSYM_EXPORT(usbd_edpt_stall),
    ESP_ELFSYM_EXPORT(usbd_edpt_stalled),
    ESP_ELFSYM_EXPORT(usbd_edpt_xfer),
    ESP_ELFSYM_EXPORT(usbd_open_edpt_pair),
#endif
    ESP_ELFSYM_END,
};
