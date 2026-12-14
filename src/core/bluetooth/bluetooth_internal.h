#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

bruce_result_t bluetooth__stack_init(void);

/* The keyboard's services (bluetooth_keyboard.c), for the NimBLE backend:
 * added before the host starts, since it takes none later, and its pairings
 * loaded each time the host is in sync with the controller. */
void bluetooth_keyboard__register(void);
void bluetooth_keyboard__synced(void);

/* Testable report translators used by the Classic HID callback. */
void bluetooth_hid__reset_input_state(void);
bruce_result_t bluetooth_hid__translate_keyboard_report(const uint8_t *data, size_t length);
bruce_result_t bluetooth_hid__translate_gamepad_report(const uint8_t *data, size_t length);
