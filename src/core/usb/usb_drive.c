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
#define USB_DRIVE__EVENTS 4
#define USB_DRIVE__MAX_FILES 5

static const char *const TAG = "usb_drive";

static StaticSemaphore_t s_lock_storage;
static SemaphoreHandle_t s_lock;
static StaticQueue_t s_events_storage;
static uint8_t s_events_buffer[USB_DRIVE__EVENTS * sizeof(msc_host_event_t)];
static QueueHandle_t s_events;
static bool s_installed;
/* The pendrive in use; one at a time. */
static msc_host_device_handle_t s_device;
static msc_host_vfs_handle_t s_vfs;
static uint8_t s_address;
static uint32_t s_release_id;

static void usb_drive__lock(void) {
    if (s_lock == NULL) s_lock = xSemaphoreCreateMutexStatic(&s_lock_storage);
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
static void usb_drive__release_locked(void) {
    if (s_device == NULL) return;
    s_release_id = 0;
    if (s_vfs != NULL) {
        storage__usb_detached();
        (void)msc_host_vfs_unregister(s_vfs);
        s_vfs = NULL;
        storage__usb_unmounted();
    }
    (void)msc_host_uninstall_device(s_device);
    s_device = NULL;
}

/* Lock held. */
static void usb_drive__mount_locked(uint8_t address) {
    if (s_device != NULL) {
        usb_drive__notify("USB drive", "Another one is in use");
        return;
    }
    esp_err_t err = msc_host_install_device(address, &s_device);
    if (err != ESP_OK) {
        s_device = NULL;
        char text[BRUCE_NOTIFICATION_TEXT_MAX];
        snprintf(text, sizeof(text), "Could not open it: %s", esp_err_to_name(err));
        usb_drive__notify("USB drive", text);
        return;
    }
    msc_host_device_info_t info = {0};
    uint64_t capacity = 0;
    if (msc_host_get_device_info(s_device, &info) == ESP_OK) {
        capacity = (uint64_t)info.sector_count * info.sector_size;
    }
    const esp_vfs_fat_mount_config_t mount = {
        .format_if_mount_failed = false,
        .max_files = USB_DRIVE__MAX_FILES,
        .allocation_unit_size = 0,
    };
    err = storage__usb_prepare() ? msc_host_vfs_register(s_device, STORAGE__USB_MOUNT_PATH, &mount, &s_vfs)
                                 : ESP_ERR_INVALID_STATE;
    if (err != ESP_OK) {
        s_vfs = NULL;
        storage__usb_unmounted();
        (void)msc_host_uninstall_device(s_device);
        s_device = NULL;
        usb_drive__notify("USB drive mount failed", esp_err_to_name(err));
        return;
    }
    storage__usb_attached(capacity);
    s_address = address;
    s_release_id = usb_host__new_release_id();
    ESP_LOGI(TAG, "mounted %04x:%04x at %s (%llu bytes)", info.idVendor, info.idProduct,
             STORAGE__USB_MOUNT_PATH, (unsigned long long)capacity);
    char text[48];
    snprintf(text, sizeof(text), "%llu MB at " STORAGE__USB_MOUNT_PATH, (unsigned long long)(capacity >> 20));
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
        } else if (event.event == MSC_DEVICE_DISCONNECTED && event.device.handle == s_device) {
            bool mounted = s_vfs != NULL;
            usb_drive__release_locked();
            ESP_LOGI(TAG, "drive unplugged");
            if (mounted) usb_drive__notify("USB drive", "Removed");
        }
        usb_drive__unlock();
    }
}

bool usb_drive__holds_host(void) { return s_device != NULL; }

void usb_drive__host_stopping(void) {
    usb_drive__lock();
    usb_drive__release_locked();
    if (s_installed) (void)msc_host_uninstall();
    s_installed = false;
    usb_drive__unlock();
}

uint32_t usb_drive__release_id(uint8_t address) {
    usb_drive__lock();
    uint32_t id = s_address == address ? s_release_id : 0;
    usb_drive__unlock();
    return id;
}

static bool usb_drive__eject_matching(uint32_t id) {
    usb_drive__lock();
    bool matches = id == 0 || s_release_id == id;
    bool mounted = matches && s_vfs != NULL;
    if (matches) usb_drive__release_locked();
    usb_drive__unlock();
    if (mounted) usb_drive__notify("USB drive", "Safe to unplug");
    return mounted;
}

bool usb_drive__release(uint32_t id) { return usb_drive__eject_matching(id); }

bruce_result_t usb_drive__eject(void) {
    return usb_drive__eject_matching(0) ? BRUCE_OK : BRUCE_ERR_NOT_FOUND;
}

#else

void usb_drive__host_started(void) {}
void usb_drive__poll(void) {}
bool usb_drive__holds_host(void) { return false; }
void usb_drive__host_stopping(void) {}
bruce_result_t usb_drive__eject(void) { return BRUCE_ERR_NOT_FOUND; }

#endif
