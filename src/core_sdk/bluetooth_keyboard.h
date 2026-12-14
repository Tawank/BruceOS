#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "core_sdk/result.h"

/**
 * @brief Bruce as a Bluetooth LE keyboard, mouse and gamepad for a computer, phone or tablet.
 */

/** @brief The name other devices show for Bruce while it is a keyboard. */
#define BRUCE_BLUETOOTH_KEYBOARD_NAME "Bruce Keyboard"

/** @brief Whether this build can be a Bluetooth keyboard (Bluetooth LE targets such as the ESP32-S3). */
bool bluetooth_keyboard__is_supported(void);

/**
 * @brief Becomes visible as a keyboard, and lets paired devices reconnect.
 *
 * Any device can pair, without a code. Pairings are remembered, the last
 * two of them. Ends with bluetooth_keyboard__stop() or the calling process.
 *
 * @return BRUCE_ERR_UNSUPPORTED if bluetooth_keyboard__is_supported() is false;
 *         BRUCE_ERR_BUSY while another process is the keyboard.
 * @permission bt
 */
bruce_result_t bluetooth_keyboard__start(void);

/** @brief Disconnects and is no longer visible. Pairings stay. */
void bluetooth_keyboard__stop(void);

/** @brief Whether a paired device is connected and takes keys. */
bool bluetooth_keyboard__connected(void);

/**
 * @brief Holds `modifiers` and up to six `keys` (0: none) down until the next report.
 *
 * The same values as usb__hid_keyboard(): BRUCE_USB_HID_MOD_* and HID usages.
 *
 * @param modifiers Modifier keys held.
 * @param keys Keys held, or NULL for none.
 * @return BRUCE_ERR_NOT_FOUND while nothing is connected.
 * @permission bt
 */
bruce_result_t bluetooth_keyboard__report(uint8_t modifiers, const uint8_t keys[6]);

/**
 * @brief Mouse: buttons (bit 0 left, 1 right, 2 middle) held, a relative move, and wheel steps (up positive).
 *
 * @return BRUCE_ERR_NOT_FOUND while nothing is connected; BRUCE_ERR_UNSUPPORTED
 *         if the device uses the keyboard alone.
 * @permission bt
 */
bruce_result_t bluetooth_keyboard__mouse(uint8_t buttons, int dx, int dy, int wheel);

/** @brief bluetooth_keyboard__gamepad_t.dpad, together for a diagonal. */
#define BRUCE_BLUETOOTH_GAMEPAD_UP 0x01
#define BRUCE_BLUETOOTH_GAMEPAD_RIGHT 0x02
#define BRUCE_BLUETOOTH_GAMEPAD_DOWN 0x04
#define BRUCE_BLUETOOTH_GAMEPAD_LEFT 0x08
/** @brief The middle button in bluetooth_keyboard__gamepad_t.buttons. */
#define BRUCE_BLUETOOTH_GAMEPAD_HOME 0x2000

/** @brief A gamepad's state, with the values its input events have (see BRUCE_INPUT_CODE_BUTTON_A). */
typedef struct {
    uint16_t buttons;    /**< Held: bit `code - BRUCE_INPUT_CODE_BUTTON_A` each, up to BUTTON_THUMB_R. */
    uint8_t dpad;        /**< BRUCE_BLUETOOTH_GAMEPAD_UP.. held. */
    int8_t axes[4];      /**< Left stick x, y, right stick x, y: -127..127, right and down positive. */
    uint8_t triggers[2]; /**< Left, right: 0..127. */
} bluetooth_keyboard__gamepad_t;

/**
 * @brief Gamepad: all of its state, until the next report.
 *
 * Laid out as Android and Linux expect. Apple devices don't take such gamepads.
 *
 * @param state The state, or NULL for nothing held.
 * @return BRUCE_ERR_NOT_FOUND while nothing is connected; BRUCE_ERR_UNSUPPORTED
 *         if the device doesn't use the gamepad.
 * @permission bt
 */
bruce_result_t bluetooth_keyboard__gamepad(const bluetooth_keyboard__gamepad_t *state);

/**
 * @brief Disconnects and forgets every paired device.
 *
 * Only while the calling process is the keyboard; it stays visible. A
 * forgotten device has to remove Bruce on its side too before pairing again.
 *
 * @permission bt
 */
bruce_result_t bluetooth_keyboard__forget(void);
