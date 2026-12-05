#pragma once

#include "hal/hal.h"

/* Awinic AW9523B, 16 GPIOs on I2C: pins 0-7 are port 0, 8-15 port 1.
 * Probing changes only the pins in `mask`: an output at its level from
 * `levels` where `outputs` has it, else an input. The rest stay as they are
 * until hal_pin_set() makes one an output. */
typedef struct {
    uint16_t mask;
    uint16_t outputs;
    uint16_t levels;
} aw9523_config_t;

extern const hal_driver_t aw9523_driver;
