#pragma once

#include <stdbool.h>
#include <stdint.h>

/* The key a US-layout keyboard presses for `c`: its HID usage and whether
 * it needs Shift. '\n' is Enter, '\t' Tab, '\b' Backspace, 0x1b Escape.
 * False for anything else (non-ASCII, other control characters). */
bool hid_text__key(char c, uint8_t *out_usage, bool *out_shift);
