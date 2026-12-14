#include "core/usb/usb_internal.h"

#include "sdkconfig.h"

#if CONFIG_SOC_USB_OTG_SUPPORTED

#include <stdio.h>

#include "core/storage/storage.h"
#include "core/usb/usb_host_internal.h"
#include "core_sdk/notification.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "usb/msc_host.h"
#include "usb/msc_host_vfs.h"

/* The driver's task, which carries out its transfers. As the USB host task. */
#define USB_DRIVE__TASK_PRIORITY 5
#define USB_DRIVE__TASK_STACK 4096
#define USB_DRIVE__EVENTS (2 * STORAGE__USB_DRIVE_COUNT)
#define USB_DRIVE__MAX_FILES 5

static const char *const TAG = "usb_drive";

static StaticSemaphore_t s_lock_storage;
static SemaphoreHandle_t s_lock;
static portMUX_TYPE s_lock_mux = portMUX_INITIALIZER_UNLOCKED;
static StaticQueue_t s_events_storage;
static uint8_t s_events_buffer[USB_DRIVE__EVENTS * sizeof(msc_host_event_t)];
static QueueHandle_t s_events;
static bool s_installed;
typedef struct {
    msc_host_device_handle_t device;
    msc_host_vfs_handle_t vfs;
    uint8_t address;
    uint32_t release_id;
} usb_drive__slot_t;

static usb_drive__slot_t s_drives[STORAGE__USB_DRIVE_COUNT];

static void usb_drive__lock(void) {
    portENTER_CRITICAL(&s_lock_mux);
    if (s_lock == NULL) s_lock = xSemaphoreCreateMutexStatic(&s_lock_storage);
    portEXIT_CRITICAL(&s_lock_mux);
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void usb_drive__unlock(void) { xSemaphoreGive(s_lock); }

static void usb_drive__notify(const char *title, const char *text) {
    (void)notification__post(
        &(bruce_notification_t){.icon = "usb", .title = title, .text = text, .duration_ms = 4000}
    );
}

/* The driver's task: installing a device makes transfers this task carries
 * out, so the USB host task does it (usb_drive__poll()). */
static void usb_drive__event(const msc_host_event_t *event, void *arg) {
    (void)arg;
    if (s_events != NULL) (void)xQueueSend(s_events, event, 0);
}

/* Lock held. Lets go of the pendrive: its paths first, so no call is halfway
 * through the filesystem when it goes. */
static bruce_result_t usb_drive__release_locked(unsigned index, bool force) {
    usb_drive__slot_t *drive = &s_drives[index];
    if (drive->device == NULL) return BRUCE_ERR_NOT_FOUND;
    if (drive->vfs != NULL) {
        bruce_result_t result = storage__usb_detached(index, force);
        if (result != BRUCE_OK) return result;
        (void)msc_host_vfs_unregister(drive->vfs);
        storage__usb_unmounted(index);
    }
    (void)msc_host_uninstall_device(drive->device);
    *drive = (usb_drive__slot_t){0};
    return BRUCE_OK;
}

/* Lock held. Keep paths stable until the individual drive leaves. */
static void usb_drive__mount_locked(uint8_t address) {
    int index = -1;
    for (int i = 0; i < STORAGE__USB_DRIVE_COUNT; ++i) {
        if (s_drives[i].device != NULL && s_drives[i].address == address) return;
        if (index < 0 && s_drives[i].device == NULL) index = i;
    }
    if (index < 0) {
        usb_drive__notify("USB drive", "All drive slots in use");
        return;
    }
    usb_drive__slot_t *drive = &s_drives[index];
    const char *path = storage__usb_mount_path(index);
    esp_err_t err = msc_host_install_device(address, &drive->device);
    if (err != ESP_OK) {
        drive->device = NULL;
        if (usb_host__out_of_channels()) return;
        char text[BRUCE_NOTIFICATION_TEXT_MAX];
        snprintf(text, sizeof(text), "Could not open it: %s", esp_err_to_name(err));
        usb_drive__notify("USB drive", text);
        return;
    }
    msc_host_device_info_t info = {0};
    uint64_t capacity = 0;
    if (msc_host_get_device_info(drive->device, &info) == ESP_OK) {
        capacity = (uint64_t)info.sector_count * info.sector_size;
    }
    const esp_vfs_fat_mount_config_t mount = {
        .format_if_mount_failed = false,
        .max_files = USB_DRIVE__MAX_FILES,
        .allocation_unit_size = 0,
    };
    err = storage__usb_prepare(index) ? msc_host_vfs_register(drive->device, path, &mount, &drive->vfs)
                                     : ESP_ERR_INVALID_STATE;
    if (err != ESP_OK) {
        drive->vfs = NULL;
        storage__usb_unmounted(index);
        (void)msc_host_uninstall_device(drive->device);
        drive->device = NULL;
        usb_drive__notify("USB drive mount failed", esp_err_to_name(err));
        return;
    }
    storage__usb_attached(index, capacity);
    drive->address = address;
    drive->release_id = usb_host__new_release_id();
    ESP_LOGI(TAG, "mounted %04x:%04x at %s (%llu bytes)", info.idVendor, info.idProduct,
             path, (unsigned long long)capacity);
    char text[48];
    snprintf(text, sizeof(text), "%llu MB at %s", (unsigned long long)(capacity >> 20), path);
    usb_drive__notify("USB drive", text);
}

void usb_drive__host_started(void) {
    if (s_events == NULL) {
        s_events = xQueueCreateStatic(USB_DRIVE__EVENTS, sizeof(msc_host_event_t), s_events_buffer, &s_events_storage);
    }
    (void)xQueueReset(s_events);
    const msc_host_driver_config_t config = {
        .create_backround_task = true,
        .task_priority = USB_DRIVE__TASK_PRIORITY,
        .stack_size = USB_DRIVE__TASK_STACK,
        .core_id = tskNO_AFFINITY,
        .callback = usb_drive__event,
    };
    usb_drive__lock();
    esp_err_t err = msc_host_install(&config);
    s_installed = err == ESP_OK;
    usb_drive__unlock();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "driver not installed: %s", esp_err_to_name(err));
        char text[BRUCE_NOTIFICATION_TEXT_MAX];
        snprintf(text, sizeof(text), "Driver failed: %s", esp_err_to_name(err));
        usb_drive__notify("USB drive", text);
    }
}

void usb_drive__poll(void) {
    msc_host_event_t event;
    while (s_installed && xQueueReceive(s_events, &event, 0) == pdPASS) {
        usb_drive__lock();
        if (event.event == MSC_DEVICE_CONNECTED) {
            usb_drive__mount_locked(event.device.address);
        } else if (event.event == MSC_DEVICE_DISCONNECTED) {
            for (unsigned i = 0; i < STORAGE__USB_DRIVE_COUNT; ++i) {
                if (s_drives[i].device != event.device.handle) continue;
                (void)usb_drive__release_locked(i, true);
                usb_drive__notify("USB drive removed", storage__usb_mount_path(i));
                break;
            }
        }
        usb_drive__unlock();
    }
}

bool usb_drive__holds_host(void) {
    usb_drive__lock();
    bool mounted = false;
    for (unsigned i = 0; i < STORAGE__USB_DRIVE_COUNT; ++i) mounted |= s_drives[i].device != NULL;
    usb_drive__unlock();
    return mounted;
}

void usb_drive__host_stopping(void) {
    usb_drive__lock();
    for (unsigned i = 0; i < STORAGE__USB_DRIVE_COUNT; ++i) (void)usb_drive__release_locked(i, true);
    if (s_installed) (void)msc_host_uninstall();
    s_installed = false;
    usb_drive__unlock();
}

uint32_t usb_drive__release_id(uint8_t address) {
    usb_drive__lock();
    uint32_t id = 0;
    for (unsigned i = 0; i < STORAGE__USB_DRIVE_COUNT; ++i) {
        if (s_drives[i].address == address) id = s_drives[i].release_id;
    }
    usb_drive__unlock();
    return id;
}

static bruce_result_t usb_drive__eject_locked(unsigned index) {
    uint8_t address = s_drives[index].address;
    bruce_result_t result = usb_drive__release_locked(index, false);
    if (result == BRUCE_OK) {
        usb_host__mark_released(address);
        usb_drive__notify("Safe to unplug", storage__usb_mount_path(index));
    } else if (result == BRUCE_ERR_BUSY) {
        usb_drive__notify("USB drive in use", storage__usb_mount_path(index));
    }
    return result;
}

bool usb_drive__release(uint32_t id) {
    usb_drive__lock();
    bruce_result_t result = BRUCE_ERR_NOT_FOUND;
    for (unsigned i = 0; i < STORAGE__USB_DRIVE_COUNT; ++i) {
        if (id == 0 || s_drives[i].release_id != id) continue;
        result = usb_drive__eject_locked(i);
        break;
    }
    usb_drive__unlock();
    return result == BRUCE_OK;
}

bruce_result_t usb_drive__eject(unsigned index) {
    usb_drive__lock();
    bruce_result_t result = usb_drive__eject_locked(index);
    usb_drive__unlock();
    return result;
}

#else

void usb_drive__host_started(void) {}
void usb_drive__poll(void) {}
bool usb_drive__holds_host(void) { return false; }
void usb_drive__host_stopping(void) {}
bruce_result_t usb_drive__eject(unsigned index) {
    (void)index;
    return BRUCE_ERR_NOT_FOUND;
}

#endif
