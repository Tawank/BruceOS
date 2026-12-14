#pragma once

#include "hal/hal.h"

/* X-Powers AXP192 PMIC (M5Stack Core2, StickC Plus): its switchable supplies
 * as GPIO-class pins, numbered by their bit in the power output control
 * register, so a rail or hog in board.c switches them like any pin. Only
 * the switches and LDO2/LDO3 voltages: the battery is a device of its own
 * (drivers/battery/axp_battery.h). */
#define AXP192_DCDC1 0
#define AXP192_DCDC3 1
#define AXP192_LDO2 2
#define AXP192_LDO3 3
#define AXP192_DCDC2 4
#define AXP192_EXTEN 6

typedef struct {
    /* Set at probe, 1800-3300 mV in 100 mV steps; 0 leaves it as it is. */
    uint16_t ldo2_mv;
    uint16_t ldo3_mv;
} axp192_config_t;

extern const hal_driver_t axp192_driver;
