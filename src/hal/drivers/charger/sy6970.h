#pragma once

#include "hal/hal.h"

/* Silergy SY6970 charger on I2C (address 0x6A). Config: none. Leaves the
 * charge settings at the chip's defaults. */
extern const hal_driver_t sy6970_driver;
/* TI BQ25896 (address 0x6B): the same registers, its own part number and
 * input types. */
extern const hal_driver_t bq25896_driver;
