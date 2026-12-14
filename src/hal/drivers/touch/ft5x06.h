#pragma once

#include "hal/hal_touch.h"

/* FocalTech FT5x06 / FT6336 touch controllers on I2C (usually 0x38).
 * Pins: "reset" (optional). Config: optional. */
typedef struct {
    hal_touch_orientation_t orientation;
} ft5x06_config_t;

extern const hal_driver_t ft5x06_driver;
