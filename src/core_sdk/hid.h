#pragma once

#include <stdint.h>

/**
 * @brief What Bruce sends as a keyboard and gamepad, the same over USB (usb.h) and Bluetooth (bluetooth_hid_device.h).
 *
 * Keys are HID usages (USB HID Usage Tables, Keyboard/Keypad page: 0x04 'a' ... 0x28 Enter).
 */

/** @brief Modifier keys held, one bit each. */
#define BRUCE_HID_MOD_LCTRL 0x01
#define BRUCE_HID_MOD_LSHIFT 0x02
#define BRUCE_HID_MOD_LALT 0x04
#define BRUCE_HID_MOD_LGUI 0x08 /**< Windows / Command key. */
#define BRUCE_HID_MOD_RCTRL 0x10
#define BRUCE_HID_MOD_RSHIFT 0x20
#define BRUCE_HID_MOD_RALT 0x40
#define BRUCE_HID_MOD_RGUI 0x80

/** @brief Keyboard LEDs the computer set (bit 0 Num Lock, 1 Caps Lock, 2 Scroll Lock). */
#define BRUCE_HID_LED_NUM_LOCK 0x01
#define BRUCE_HID_LED_CAPS_LOCK 0x02
#define BRUCE_HID_LED_SCROLL_LOCK 0x04

/** @brief hid__gamepad_t.dpad, together for a diagonal. */
#define BRUCE_HID_GAMEPAD_UP 0x01
#define BRUCE_HID_GAMEPAD_RIGHT 0x02
#define BRUCE_HID_GAMEPAD_DOWN 0x04
#define BRUCE_HID_GAMEPAD_LEFT 0x08
/** @brief The middle button in hid__gamepad_t.buttons. */
#define BRUCE_HID_GAMEPAD_HOME 0x2000

/** @brief A gamepad's state, with the values its input events have (see BRUCE_INPUT_CODE_BUTTON_A). */
typedef struct {
    uint16_t buttons;    /**< Held: bit `code - BRUCE_INPUT_CODE_BUTTON_A` each, up to BUTTON_THUMB_R. */
    uint8_t dpad;        /**< BRUCE_HID_GAMEPAD_UP.. held. */
    int8_t axes[4];      /**< Left stick x, y, right stick x, y: -127..127, right and down positive. */
    uint8_t triggers[2]; /**< Left, right: 0..127. */
} hid__gamepad_t;
