#pragma once

#include <stdbool.h>

/* The board's addressable RGB LEDs (a HAL_CLASS_LED_STRIP device), lit by
 * the LED settings (core_sdk/config.h's led_*) with the legacy Bruce effects.
 * Settings take effect within a frame (50 ms); nothing needs applying. */

/* After the configuration and the HAL: starts the effects, if the board has LEDs. */
void led__init(void);
/* Off while the device sleeps or powers off, without changing the settings. */
void led__suspend(bool off);
/* The encoder turned `detents` (clockwise positive): at the "sync to
 * encoder" speed each one is a step of the effect; at "sync to encoder
 * rotation" the effect turns with the knob. */
void led__encoder_step(int detents);
