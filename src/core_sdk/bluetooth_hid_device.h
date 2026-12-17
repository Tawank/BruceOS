#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "core_sdk/hid.h"
#include "core_sdk/result.h"

/**
 * @brief Bruce as a Bluetooth LE keyboard, mouse and gamepad for a computer, phone or tablet.
 *
 * For keyboard input see bluetooth.h (BLE) and bluetooth_hid_host.h (Classic).
 */

/** @brief The name other devices show for Bruce while it is a keyboard. */
#define BRUCE_BLUETOOTH_HID_DEVICE_NAME "Bruce Keyboard"

/** @brief Whether this build can be a Bluetooth keyboard (Bluetooth LE targets such as the ESP32-S3). */
bool bluetooth_hid_device__is_supported(void);

/**
 * @brief Becomes visible as a keyboard, and lets paired devices reconnect.
 *
 * Any device can pair, without a code. Pairings are remembered, the last
 * two of them. Ends with bluetooth_hid_device__stop() or the calling process.
 *
 * @return BRUCE_ERR_UNSUPPORTED if bluetooth_hid_device__is_supported() is false;
 *         BRUCE_ERR_BUSY while another process is the keyboard.
 * @permission bt
 */
bruce_result_t bluetooth_hid_device__start(void);

/** @brief Disconnects and is no longer visible. Pairings stay. */
void bluetooth_hid_device__stop(void);

/** @brief Whether a paired device is connected and takes keys. */
bool bluetooth_hid_device__connected(void);

/**
 * @brief Holds `modifiers` and up to six `keys` (0: none) down until the next report.
 *
 * The same values as usb__hid_keyboard(): BRUCE_HID_MOD_* and HID usages.
 *
 * @param modifiers Modifier keys held.
 * @param keys Keys held, or NULL for none.
 * @return BRUCE_ERR_NOT_FOUND while nothing is connected.
 * @permission bt
 */
bruce_result_t bluetooth_hid_device__keyboard(uint8_t modifiers, const uint8_t keys[6]);

/**
 * @brief Mouse: buttons (bit 0 left, 1 right, 2 middle) held, a relative move, and wheel steps (up positive).
 *
 * @return BRUCE_ERR_NOT_FOUND while nothing is connected; BRUCE_ERR_UNSUPPORTED
 *         if the device uses the keyboard alone.
 * @permission bt
 */
bruce_result_t bluetooth_hid_device__mouse(uint8_t buttons, int dx, int dy, int wheel);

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
bruce_result_t bluetooth_hid_device__gamepad(const hid__gamepad_t *state);

/**
 * @brief Media key: holds one Consumer page usage down until the next report.
 *
 * The same usages as usb__hid_consumer(), e.g. 0xCD Play/Pause, 0xE9 Volume Up.
 *
 * @param usage The key held, or 0 for none.
 * @return BRUCE_ERR_NOT_FOUND while nothing is connected; BRUCE_ERR_UNSUPPORTED
 *         if the device doesn't use media keys.
 * @permission bt
 */
bruce_result_t bluetooth_hid_device__consumer(uint16_t usage);

/**
 * @brief Disconnects and forgets every paired device.
 *
 * Only while the calling process is the keyboard; it stays visible. A
 * forgotten device has to remove Bruce on its side too before pairing again.
 *
 * @permission bt
 */
bruce_result_t bluetooth_hid_device__forget(void);
