#pragma once

#include "hal/hal.h"

/* A lithium cell read through a 1:2 divider on an ADC pin, "sense", for
 * boards without a fuel gauge: the charge is estimated from the voltage.
 * Config: none. */
extern const hal_driver_t adc_battery_driver;
