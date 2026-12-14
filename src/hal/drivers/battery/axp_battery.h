#pragma once

#include "hal/hal.h"

/* The battery side of X-Powers' PMICs on I2C (usually address 0x34), as a
 * device of its own next to the PMIC's supplies (drivers/pmic). Config:
 * none. The AXP2101 has a fuel gauge; the AXP192 only measures the voltage. */
extern const hal_driver_t axp2101_battery_driver;
extern const hal_driver_t axp192_battery_driver;
