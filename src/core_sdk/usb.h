#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "core_sdk/result.h"

/**
 * @brief What the USB port does.
 *
 * One mode at a time, on targets with USB OTG (ESP32-S3). Every mode but
 * the default takes the port away from the USB serial console.
 */
typedef enum {
    BRUCE_USB_MODE_CONSOLE = 0, /**< Default: the USB serial console. */
    BRUCE_USB_MODE_HOST,        /**< Bruce powers the port if the board can; a keyboard or mouse plugged in controls Bruce,
                                     a pendrive mounts at /usb, a serial adapter is core_sdk/usb_serial.h's. */
    BRUCE_USB_MODE_DRIVE,       /**< A computer sees the SD card as a USB drive; Bruce can't use the card meanwhile. */
    BRUCE_USB_MODE_MTP,         /**< A computer browses Bruce's files (internal flash and SD card), like a phone's. */
    BRUCE_USB_MODE_HID,         /**< Bruce is a keyboard and mouse that controls the computer. */
    BRUCE_USB_MODE_COUNT,
} bruce_usb_mode_t;

/**
 * @brief Whether this board can use `mode`. Host works on every target with USB
 * OTG, but only a board with a charger able to power the port, or a host port
 * it powers itself (T-Display-P4), feeds the device; elsewhere it needs a
 * powered hub or its own power. Drive and MTP need PSRAM and the usb_storage library in /lib.
 */
bool usb__mode_supported(bruce_usb_mode_t mode);

/** @brief The mode in use now. Host falls back to Console once its device is gone, unless usb__host_by_default(). */
bruce_usb_mode_t usb__mode(void);

/**
 * @brief Switches the port to `mode` now. Not remembered; see usb__set_boot_mode().
 *
 * @return BRUCE_ERR_UNSUPPORTED if the board can't;
 *         BRUCE_ERR_BUSY for Host while a computer or charger is plugged in
 *         (boards whose charger powers the port),
 *         and for Drive while a file on the SD card is open;
 *         BRUCE_ERR_NOT_FOUND for Drive without an SD card;
 *         BRUCE_ERR_NOT_INITIALIZED for Drive and MTP while the usb_storage
 *         library (/lib/usb_storage_<chip>.so) is missing.
 *         On failure the port is back on the console.
 */
bruce_result_t usb__set_mode(bruce_usb_mode_t mode);

/**
 * @brief Whether Host is the port's default mode, in place of Console: the
 * board powers its host port itself and the console isn't on it (T-Display-P4).
 * There Host keeps waiting for devices, taking each one plugged in, until
 * another mode is chosen.
 */
bool usb__host_by_default(void);

/** @brief The mode applied at boot (Console, or Host where usb__host_by_default(), unless set). */
bruce_usb_mode_t usb__boot_mode(void);

/** @brief Remembers `mode` for the next boots. Host is stored as the default: Console, or Host where usb__host_by_default(). */
bruce_result_t usb__set_boot_mode(bruce_usb_mode_t mode);

/**
 * @brief Whether the other end is there: in Host a device is plugged in, in
 * Drive, MTP and HID a computer has set Bruce up and isn't asleep.
 */
bool usb__connected(void);

#define BRUCE_USB_HOST_DEVICE_LIMIT 16
#define BRUCE_USB_HOST_DETAIL_MAX 800

typedef struct {
    const char *kind;     /**< Static device class label. */
    uint32_t release_id;  /**< Zero if Bruce cannot release the device's interfaces here. */
    uint16_t vid;
    uint16_t pid;
    uint8_t address;
    bool released;       /**< Bruce released this device while it is still plugged in. */
    uint8_t channels_used; /**< Allocated host channels, including the control channel. */
    const char *detail;    /**< Why a HID device isn't supported, for reporting it: one line, up to
                                BRUCE_USB_HOST_DETAIL_MAX long; else NULL. Static. */
} bruce_usb_host_device_t;

typedef struct {
    bruce_usb_host_device_t devices[BRUCE_USB_HOST_DEVICE_LIMIT];
    uint8_t count;
    uint8_t channels_used;
    uint8_t channels_total;
} bruce_usb_host_devices_t;

/** Snapshot enumerated devices, including hubs, and controller channel usage in Host mode. */
bruce_result_t usb__host_devices(bruce_usb_host_devices_t *out);

/** Request an updated inventory and extend the Host discovery timeout.
 * Returns whether the inventory changed or Host is stopping. Pass NULL
 * to keep discovery running without comparing a snapshot. */
bool usb__host_devices_changed(const bruce_usb_host_devices_t *snapshot);

/** Queue release of Bruce's interfaces or safe ejection of the selected drive. Replug to use it again.
 * The USB device remains enumerated until physically unplugged. */
bruce_result_t usb__host_release(uint32_t release_id);

/* -------------------------------------------------------------------------
 * HID mode: Bruce as the computer's keyboard and mouse.
 * Each call returns BRUCE_ERR_INVALID_STATE outside BRUCE_USB_MODE_HID and
 * BRUCE_ERR_NOT_FOUND while no computer is connected. A host that only knows
 * boot keyboards (a BIOS, another Bruce in Host mode) gets the keyboard
 * alone: mouse and media keys return BRUCE_ERR_UNSUPPORTED there. Keys are HID usages
 * (USB HID Usage Tables, Keyboard/Keypad page: 0x04 'a' ... 0x28 Enter).
 * ---------------------------------------------------------------------- */

#define BRUCE_USB_HID_MOD_LCTRL 0x01
#define BRUCE_USB_HID_MOD_LSHIFT 0x02
#define BRUCE_USB_HID_MOD_LALT 0x04
#define BRUCE_USB_HID_MOD_LGUI 0x08 /**< Windows / Command key. */
#define BRUCE_USB_HID_MOD_RCTRL 0x10
#define BRUCE_USB_HID_MOD_RSHIFT 0x20
#define BRUCE_USB_HID_MOD_RALT 0x40
#define BRUCE_USB_HID_MOD_RGUI 0x80

/** @brief Keyboard LEDs the computer set (bit 0 Num Lock, 1 Caps Lock, 2 Scroll Lock). */
#define BRUCE_USB_HID_LED_NUM_LOCK 0x01
#define BRUCE_USB_HID_LED_CAPS_LOCK 0x02
#define BRUCE_USB_HID_LED_SCROLL_LOCK 0x04

/**
 * @brief The key that types `c` on a US-layout keyboard, in any USB mode.
 *
 * @param out_modifiers Receives BRUCE_USB_HID_MOD_LSHIFT if it needs Shift, else 0.
 * @param out_key Receives the key's HID usage.
 * @return false for a character a US keyboard can't type.
 */
bool usb__hid_text_key(char c, uint8_t *out_modifiers, uint8_t *out_key);

/** @brief Holds `modifiers` and up to six `keys` (0: none) down until the next report. */
bruce_result_t usb__hid_keyboard(uint8_t modifiers, const uint8_t keys[6]);

/** @brief Presses and releases one key with `modifiers` (e.g. GUI+r: 0x08, 0x15). */
bruce_result_t usb__hid_key_tap(uint8_t modifiers, uint8_t key);

/**
 * @brief Types `text` as a US-layout keyboard would. `\n` is Enter, `\t` Tab.
 *
 * Characters a US keyboard can't type are skipped. Returns when done.
 */
bruce_result_t usb__hid_type(const char *text);

/** @brief Mouse: buttons (bit 0 left, 1 right, 2 middle) held, and a relative move. */
bruce_result_t usb__hid_mouse(uint8_t buttons, int dx, int dy, int wheel);

/** @brief Taps a Consumer page key, e.g. 0xE9 Volume Up, 0xEA Down, 0xCD Play/Pause. */
bruce_result_t usb__hid_consumer_tap(uint16_t usage);

/** @brief The keyboard LEDs (BRUCE_USB_HID_LED_*) the computer last set. */
uint8_t usb__hid_leds(void);
