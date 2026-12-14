#pragma once

#include "hal/hal_keypad.h"

/* A key matrix scanned by the SoC, wired as the Cardputer's: a 3-to-8
 * decoder (74HC138) on "out0".."out2" picks one of eight columns, and keys
 * pull "in0".."in6" low. Its keys are numbered as the Cardputer ADV's
 * TCA8418 numbers them, so both share one layout. Scanned on every read. */
extern const hal_driver_t matrix_keypad_driver;
