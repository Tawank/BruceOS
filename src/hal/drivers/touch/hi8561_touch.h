#pragma once

#include "hal/hal_touch.h"

/* The touch side of a Himax HI8561 display driver (TDDI) on I2C (0x68).
 * Pins: "reset" (optional). It reports in screen pixels. The chip comes
 * up with the display, so it is reset and set up on the first read (after
 * the display has started), finding its coordinate report in the
 * firmware's section table, as LilyGO's cpp_bus_driver Hi8561Touch does. */
typedef struct {
    hal_touch_orientation_t orientation;
} hi8561_touch_config_t;

extern const hal_driver_t hi8561_touch_driver;
