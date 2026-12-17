#include "usb_internal.h"

#include "sdkconfig.h"

#if defined(CONFIG_SOC_USB_OTG_SUPPORTED) && defined(CONFIG_TINYUSB_HID_COUNT)
#define USB_DEVICE__ENABLED 1
#else
#define USB_DEVICE__ENABLED 0
#endif

#if USB_DEVICE__ENABLED

#include <string.h>

#include "core/hid/hid_text.h"
#include "core/storage/storage.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/hal.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"

/* USB Drive and MTP come from the usb_storage library in /lib
 * (core/usb/usb_storage_lib.h), which needs executable PSRAM to stay loaded
 * outside any app (lib__open_core()). The drive is the board's SD card. */
#if CONFIG_ELF_LOADER_LOAD_PSRAM
#define USB_DEVICE__MTP 1
#include "core/lib/lib.h"
#include "class/msc/msc.h" /* Descriptor constants only: the drivers are in the library. */
/* mtp.h is empty with CFG_TUD_MTP 0; TUD_MTP_DESCRIPTOR() needs these two
 * (PIMA 15740 still image class, as in mtp.h). */
#define MTP_SUBCLASS_STILL_IMAGE 1
#define MTP_PROTOCOL_PIMA_15470 1
#include "device/usbd_pvt.h"
#include "esp_vfs_fat.h"
#include "usb_storage_lib.h"
#if CONFIG_SOC_SDMMC_HOST_SUPPORTED
#define USB_DEVICE__DRIVE 1
#else
#define USB_DEVICE__DRIVE 0
#endif
#else
#define USB_DEVICE__MTP 0
#define USB_DEVICE__DRIVE 0
#endif
#if CONFIG_TINYUSB_HID_COUNT > 0
#define USB_DEVICE__HID 1
#else
#define USB_DEVICE__HID 0
#endif

/* Espressif's VID; the PIDs follow esp_tinyusb's own class bitmap
 * (MSC 1<<1, HID 1<<2, MTP 1<<6), so a computer keeps one driver per mode. */
#define USB_DEVICE__VID 0x303A
#define USB_DEVICE__PID_DRIVE 0x4002
#define USB_DEVICE__PID_HID 0x4004
#define USB_DEVICE__PID_MTP 0x4040
#define USB_DEVICE__EP_OUT 0x01
#define USB_DEVICE__EP_IN 0x81
#define USB_DEVICE__EP_EVENT 0x82
#define USB_DEVICE__FS_PACKET 64
/* How long a HID report waits for the previous one to leave. */
#define USB_DEVICE__HID_WAIT_MS 250
#define USB_DEVICE__HID_REPORT_KEYBOARD 1
#define USB_DEVICE__HID_REPORT_MOUSE 2
#define USB_DEVICE__HID_REPORT_CONSUMER 3

enum {
    USB_DEVICE__STR_LANGUAGE,
    USB_DEVICE__STR_MANUFACTURER,
    USB_DEVICE__STR_PRODUCT,
    USB_DEVICE__STR_SERIAL,
    USB_DEVICE__STR_INTERFACE,
    USB_DEVICE__STR_COUNT,
};

static const char *const TAG = "usb_device";
static volatile bruce_usb_mode_t s_mode = BRUCE_USB_MODE_CONSOLE;
static tusb_desc_device_t s_device_descriptor;
static const char *s_strings[USB_DEVICE__STR_COUNT];

static void usb_device__fill_descriptors(uint16_t pid, const char *product, const char *interface) {
    s_device_descriptor = (tusb_desc_device_t){
        .bLength = sizeof(tusb_desc_device_t),
        .bDescriptorType = TUSB_DESC_DEVICE,
        .bcdUSB = 0x0200,
        .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
        .idVendor = USB_DEVICE__VID,
        .idProduct = pid,
        .bcdDevice = 0x0100,
        .iManufacturer = USB_DEVICE__STR_MANUFACTURER,
        .iProduct = USB_DEVICE__STR_PRODUCT,
        .iSerialNumber = USB_DEVICE__STR_SERIAL,
        .bNumConfigurations = 1,
    };
    static const char language[] = {0x09, 0x04}; /* English (0x0409). */
    s_strings[USB_DEVICE__STR_LANGUAGE] = language;
    s_strings[USB_DEVICE__STR_MANUFACTURER] = "Bruce";
    s_strings[USB_DEVICE__STR_PRODUCT] = product;
    s_strings[USB_DEVICE__STR_SERIAL] = NULL; /* esp_tinyusb: the chip's MAC. */
    s_strings[USB_DEVICE__STR_INTERFACE] = interface;
}

static esp_err_t usb_device__install(const uint8_t *config_descriptor) {
    tinyusb_config_t config = TINYUSB_DEFAULT_CONFIG();
    config.descriptor.device = &s_device_descriptor;
    config.descriptor.string = s_strings;
    config.descriptor.string_count = USB_DEVICE__STR_COUNT;
    config.descriptor.full_speed_config = config_descriptor;
    return tinyusb_driver_install(&config);
}

/* ---------------------------------------------------- usb_storage library -- */

#if USB_DEVICE__MTP
#define USB_DEVICE__STORAGE_LIB "usb_storage"
static lib_handle_t *s_storage_lib;
static const usb_storage_lib_t *s_storage;
/* The library's class driver while Drive or MTP runs, for TinyUSB. */
static const usbd_class_driver_t *s_app_driver;

usbd_class_driver_t const *usbd_app_driver_get_cb(uint8_t *driver_count) {
    *driver_count = s_app_driver != NULL ? 1 : 0;
    return s_app_driver;
}

static bruce_result_t usb_device__storage_open(void) {
    const void *api = NULL;
    bruce_result_t result = lib__open_core(USB_DEVICE__STORAGE_LIB, &s_storage_lib, &api);
    if (result == BRUCE_ERR_NOT_FOUND) return BRUCE_ERR_NOT_INITIALIZED;
    if (result != BRUCE_OK) return result;
    s_storage = api;
    if (s_storage->abi != USB_STORAGE_LIB_ABI) {
        ESP_LOGW(TAG, "%s: ABI %lu, want %d", USB_DEVICE__STORAGE_LIB, (unsigned long)s_storage->abi,
                 USB_STORAGE_LIB_ABI);
        lib__close(s_storage_lib);
        s_storage_lib = NULL;
        s_storage = NULL;
        return BRUCE_ERR_ABI_MISMATCH;
    }
    return BRUCE_OK;
}

static void usb_device__storage_close(void) {
    s_app_driver = NULL;
    lib__close(s_storage_lib);
    s_storage_lib = NULL;
    s_storage = NULL;
}

static bruce_result_t usb_device__result(esp_err_t err) {
    return err == ESP_OK ? BRUCE_OK : err == ESP_ERR_NO_MEM ? BRUCE_ERR_NO_MEMORY : BRUCE_ERR_IO;
}
#endif

/* ---------------------------------------------------------------- Drive -- */

#if USB_DEVICE__DRIVE
static const uint8_t s_drive_config[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, TUD_CONFIG_DESC_LEN + TUD_MSC_DESC_LEN, 0, 100),
    TUD_MSC_DESCRIPTOR(0, USB_DEVICE__STR_INTERFACE, USB_DEVICE__EP_OUT, USB_DEVICE__EP_IN, USB_DEVICE__FS_PACKET),
};

/* After tinyusb_driver_uninstall(), so nothing of the library runs any more. */
static void usb_device__drive_stop(void) {
    s_storage->drive_stop();
    usb_device__storage_close();
    (void)storage__sd_reclaim();
}

static bruce_result_t usb_device__drive_start(void) {
    bruce_result_t result = usb_device__storage_open();
    if (result != BRUCE_OK) return result;
    sdmmc_card_t *card = NULL;
    result = storage__sd_lend(&card);
    if (result != BRUCE_OK) {
        usb_device__storage_close();
        return result;
    }
    esp_err_t err = s_storage->drive_start(card);
    if (err == ESP_OK) {
        s_app_driver = s_storage->msc_driver;
        usb_device__fill_descriptors(USB_DEVICE__PID_DRIVE, "Bruce USB Drive", "Bruce SD card");
        err = usb_device__install(s_drive_config);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "USB drive failed: %s", esp_err_to_name(err));
        usb_device__drive_stop();
    }
    return usb_device__result(err);
}
#endif

/* ------------------------------------------------------------------ MTP -- */

#if USB_DEVICE__MTP
static const uint8_t s_mtp_config[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, TUD_CONFIG_DESC_LEN + TUD_MTP_DESC_LEN, 0, 100),
    TUD_MTP_DESCRIPTOR(0, USB_DEVICE__STR_INTERFACE, USB_DEVICE__EP_EVENT, 64, 1, USB_DEVICE__EP_OUT,
                       USB_DEVICE__EP_IN, USB_DEVICE__FS_PACKET),
};

static esp_err_t usb_device__mtp_space(const char *base_path, uint64_t *total, uint64_t *free_bytes) {
    /* 64-bit for cards past 4 GB; storage__get_usage_internal() is size_t. */
    if (storage__is_sd_path(base_path)) return esp_vfs_fat_info(STORAGE__SD_MOUNT_PATH, total, free_bytes);
    size_t total_bytes = 0;
    size_t used_bytes = 0;
    if (!storage__get_usage_internal(base_path, &total_bytes, &used_bytes)) return ESP_ERR_NOT_FOUND;
    *total = total_bytes;
    *free_bytes = total_bytes > used_bytes ? total_bytes - used_bytes : 0;
    return ESP_OK;
}

/* The internal storage's root holds /sdcard and extra partitions' mount
 * directories: those are other storages (or none), not folders to delete. */
static bool usb_device__mtp_hidden(const char *path) { return storage__is_mount_point(path); }

static void usb_device__mtp_stop(void) {
    s_storage->mtp_stop();
    usb_device__storage_close();
}

static bruce_result_t usb_device__mtp_start(void) {
    bruce_result_t result = usb_device__storage_open();
    if (result != BRUCE_OK) return result;
    usb_storage_lib_mtp_config_t config = {
        .manufacturer = "Bruce",
        .model = "Bruce",
        .space = usb_device__mtp_space,
        .hidden = usb_device__mtp_hidden,
        /* LittleFS is the VFS root (STORAGE__MOUNT_PATH ""), so "/" reaches it. */
        .storages = {{.base_path = "/", .name = "Internal"}},
        .storage_count = 1,
    };
    if (storage__sd_is_ready()) {
        config.storages[config.storage_count++] =
            (usb_storage_lib_mtp_storage_t){.base_path = STORAGE__SD_MOUNT_PATH, .name = "SD card", .removable = true};
    }
    esp_err_t err = s_storage->mtp_start(&config);
    if (err == ESP_OK) {
        s_app_driver = s_storage->mtp_driver;
        /* libmtp (Linux: udev's mtp-probe, so Dolphin, GNOME Files) takes an
         * unknown VID:PID as MTP only if an interface's name contains "MTP". */
        usb_device__fill_descriptors(USB_DEVICE__PID_MTP, "Bruce", "Bruce MTP");
        err = usb_device__install(s_mtp_config);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MTP failed: %s", esp_err_to_name(err));
        usb_device__mtp_stop();
    }
    return usb_device__result(err);
}
#endif

/* ------------------------------------------------------------------ HID -- */

#if USB_DEVICE__HID
static const uint8_t s_hid_report[] = {
    TUD_HID_REPORT_DESC_KEYBOARD(HID_REPORT_ID(USB_DEVICE__HID_REPORT_KEYBOARD)),
    TUD_HID_REPORT_DESC_MOUSE(HID_REPORT_ID(USB_DEVICE__HID_REPORT_MOUSE)),
    TUD_HID_REPORT_DESC_CONSUMER(HID_REPORT_ID(USB_DEVICE__HID_REPORT_CONSUMER)),
};
/* A boot keyboard, so that hosts which only know those (a BIOS, a KVM switch,
 * Bruce's own Host mode) can use it too. They ask for the boot protocol;
 * computers stay with the report protocol and the descriptor above. */
static const uint8_t s_hid_config[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, TUD_CONFIG_DESC_LEN + TUD_HID_DESC_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_HID_DESCRIPTOR(0, USB_DEVICE__STR_INTERFACE, HID_ITF_PROTOCOL_KEYBOARD, sizeof(s_hid_report),
                       USB_DEVICE__EP_IN, 16, 1),
};
static StaticSemaphore_t s_hid_lock_storage;
static SemaphoreHandle_t s_hid_lock;
static volatile uint8_t s_hid_leds;

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance) {
    (void)instance;
    return s_hid_report;
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, uint8_t *buffer,
                               uint16_t reqlen) {
    (void)instance;
    (void)report_id;
    (void)report_type;
    (void)buffer;
    (void)reqlen;
    return 0;
}

/* The keyboard's LEDs; the last byte, whether or not the report ID came along. */
void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type, uint8_t const *buffer,
                           uint16_t bufsize) {
    (void)instance;
    if (report_type == HID_REPORT_TYPE_OUTPUT && bufsize > 0 &&
        (report_id == USB_DEVICE__HID_REPORT_KEYBOARD || report_id == 0)) {
        s_hid_leds = buffer[bufsize - 1];
    }
}

static bruce_result_t usb_device__hid_start(void) {
    if (s_hid_lock == NULL) s_hid_lock = xSemaphoreCreateMutexStatic(&s_hid_lock_storage);
    s_hid_leds = 0;
    usb_device__fill_descriptors(USB_DEVICE__PID_HID, "Bruce Keyboard", "Bruce keyboard and mouse");
    esp_err_t err = usb_device__install(s_hid_config);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "HID failed: %s", esp_err_to_name(err));
        return err == ESP_ERR_NO_MEM ? BRUCE_ERR_NO_MEMORY : BRUCE_ERR_IO;
    }
    return BRUCE_OK;
}

/* Waits for the computer to take the last report, then queues this one. */
static bruce_result_t usb_device__hid_send(uint8_t report_id, const void *report, uint16_t length) {
    if (s_mode != BRUCE_USB_MODE_HID) return BRUCE_ERR_INVALID_STATE;
    xSemaphoreTake(s_hid_lock, portMAX_DELAY);
    bruce_result_t result = BRUCE_OK;
    if (!tud_mounted()) {
        result = BRUCE_ERR_NOT_FOUND;
    } else {
        if (tud_suspended()) (void)tud_remote_wakeup();
        int waited = 0;
        while (!tud_hid_ready() && tud_mounted() && waited < USB_DEVICE__HID_WAIT_MS) {
            vTaskDelay(1);
            waited += portTICK_PERIOD_MS;
        }
        /* Boot reports are the keyboard's 8 bytes alone, without an ID. */
        bool boot = tud_hid_get_protocol() == HID_PROTOCOL_BOOT;
        if (!tud_mounted()) {
            result = BRUCE_ERR_NOT_FOUND;
        } else if (!tud_hid_ready()) {
            result = BRUCE_ERR_TIMEOUT;
        } else if (boot && report_id != USB_DEVICE__HID_REPORT_KEYBOARD) {
            result = BRUCE_ERR_UNSUPPORTED;
        } else if (!tud_hid_report(boot ? 0 : report_id, report, length)) {
            result = BRUCE_ERR_IO;
        }
    }
    xSemaphoreGive(s_hid_lock);
    return result;
}
#endif

/* ----------------------------------------------------------- Lifecycle -- */

bool usb_device__supported(bruce_usb_mode_t mode) {
    switch (mode) {
#if USB_DEVICE__DRIVE
        case BRUCE_USB_MODE_DRIVE: return hal_device_find("sd") != NULL;
#endif
#if USB_DEVICE__MTP
        case BRUCE_USB_MODE_MTP: return true;
#endif
#if USB_DEVICE__HID
        case BRUCE_USB_MODE_HID: return true;
#endif
        default: return false;
    }
}

bruce_result_t usb_device__start(bruce_usb_mode_t mode) {
    if (!usb_device__supported(mode)) return BRUCE_ERR_UNSUPPORTED;
    if (s_mode != BRUCE_USB_MODE_CONSOLE) return BRUCE_ERR_INVALID_STATE;
    usb__console_detach();
    bruce_result_t result = BRUCE_ERR_UNSUPPORTED;
    switch (mode) {
#if USB_DEVICE__DRIVE
        case BRUCE_USB_MODE_DRIVE: result = usb_device__drive_start(); break;
#endif
#if USB_DEVICE__MTP
        case BRUCE_USB_MODE_MTP: result = usb_device__mtp_start(); break;
#endif
#if USB_DEVICE__HID
        case BRUCE_USB_MODE_HID: result = usb_device__hid_start(); break;
#endif
        default: break;
    }
    if (result != BRUCE_OK) {
        usb__console_attach();
        return result;
    }
    s_mode = mode;
    return BRUCE_OK;
}

void usb_device__stop(void) {
    bruce_usb_mode_t mode = s_mode;
    if (mode == BRUCE_USB_MODE_CONSOLE) return;
#if USB_DEVICE__HID
    /* No report half-sent while the stack goes. */
    if (s_hid_lock != NULL) xSemaphoreTake(s_hid_lock, portMAX_DELAY);
    s_mode = BRUCE_USB_MODE_CONSOLE;
    if (s_hid_lock != NULL) xSemaphoreGive(s_hid_lock);
#else
    s_mode = BRUCE_USB_MODE_CONSOLE;
#endif
    esp_err_t err = tinyusb_driver_uninstall();
    if (err != ESP_OK) ESP_LOGW(TAG, "TinyUSB uninstall: %s", esp_err_to_name(err));
#if USB_DEVICE__DRIVE
    if (mode == BRUCE_USB_MODE_DRIVE) usb_device__drive_stop();
#endif
#if USB_DEVICE__MTP
    if (mode == BRUCE_USB_MODE_MTP) usb_device__mtp_stop();
#endif
    usb__console_attach();
}

bruce_usb_mode_t usb_device__mode(void) { return s_mode; }

bool usb_device__connected(void) { return s_mode != BRUCE_USB_MODE_CONSOLE && tud_mounted() && !tud_suspended(); }

/* ------------------------------------------------------------- HID API -- */

#if USB_DEVICE__HID
bruce_result_t usb__hid_keyboard(uint8_t modifiers, const uint8_t keys[6]) {
    uint8_t report[8] = {modifiers, 0};
    if (keys != NULL) memcpy(&report[2], keys, 6);
    return usb_device__hid_send(USB_DEVICE__HID_REPORT_KEYBOARD, report, sizeof(report));
}

bruce_result_t usb__hid_key_tap(uint8_t modifiers, uint8_t key) {
    const uint8_t keys[6] = {key};
    bruce_result_t result = usb__hid_keyboard(modifiers, keys);
    bruce_result_t released = usb__hid_keyboard(0, NULL);
    return result != BRUCE_OK ? result : released;
}

bruce_result_t usb__hid_type(const char *text) {
    if (text == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    for (; *text != '\0'; ++text) {
        uint8_t usage = 0;
        bool shift = false;
        if (!hid_text__key(*text, &usage, &shift)) continue;
        bruce_result_t result = usb__hid_key_tap(shift ? BRUCE_HID_MOD_LSHIFT : 0, usage);
        if (result != BRUCE_OK) return result;
    }
    return BRUCE_OK;
}

static int8_t usb_device__clamp(int value) { return (int8_t)(value < -127 ? -127 : value > 127 ? 127 : value); }

bruce_result_t usb__hid_mouse(uint8_t buttons, int dx, int dy, int wheel) {
    /* Moves past one report's range go out in steps. */
    bruce_result_t result = BRUCE_OK;
    do {
        int8_t x = usb_device__clamp(dx);
        int8_t y = usb_device__clamp(dy);
        int8_t w = usb_device__clamp(wheel);
        const hid_mouse_report_t report = {.buttons = buttons, .x = x, .y = y, .wheel = w, .pan = 0};
        result = usb_device__hid_send(USB_DEVICE__HID_REPORT_MOUSE, &report, sizeof(report));
        dx -= x;
        dy -= y;
        wheel -= w;
    } while (result == BRUCE_OK && (dx != 0 || dy != 0 || wheel != 0));
    return result;
}

bruce_result_t usb__hid_consumer(uint16_t usage) {
    return usb_device__hid_send(USB_DEVICE__HID_REPORT_CONSUMER, &usage, sizeof(usage));
}

bruce_result_t usb__hid_consumer_tap(uint16_t usage) {
    bruce_result_t result = usb__hid_consumer(usage);
    bruce_result_t released = usb__hid_consumer(0);
    return result != BRUCE_OK ? result : released;
}

uint8_t usb__hid_leds(void) { return s_mode == BRUCE_USB_MODE_HID ? s_hid_leds : 0; }
#endif

#else /* !USB_DEVICE__ENABLED */

bool usb_device__supported(bruce_usb_mode_t mode) {
    (void)mode;
    return false;
}

bruce_result_t usb_device__start(bruce_usb_mode_t mode) {
    (void)mode;
    return BRUCE_ERR_UNSUPPORTED;
}

void usb_device__stop(void) {}

bruce_usb_mode_t usb_device__mode(void) { return BRUCE_USB_MODE_CONSOLE; }

bool usb_device__connected(void) { return false; }

#endif

#if !USB_DEVICE__ENABLED || !(CONFIG_TINYUSB_HID_COUNT > 0)
bruce_result_t usb__hid_keyboard(uint8_t modifiers, const uint8_t keys[6]) {
    (void)modifiers;
    (void)keys;
    return BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t usb__hid_key_tap(uint8_t modifiers, uint8_t key) {
    (void)modifiers;
    (void)key;
    return BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t usb__hid_type(const char *text) {
    (void)text;
    return BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t usb__hid_mouse(uint8_t buttons, int dx, int dy, int wheel) {
    (void)buttons;
    (void)dx;
    (void)dy;
    (void)wheel;
    return BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t usb__hid_consumer(uint16_t usage) {
    (void)usage;
    return BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t usb__hid_consumer_tap(uint16_t usage) {
    (void)usage;
    return BRUCE_ERR_UNSUPPORTED;
}

uint8_t usb__hid_leds(void) { return 0; }
#endif
