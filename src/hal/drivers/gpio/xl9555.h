#pragma once

#include "hal/hal.h"

/* XINLUDA XL9555, 16 GPIOs on I2C; also sold as XL9535/TCA9555/PCA9555,
 * same registers. */
typedef struct {
    /* Every pin but `inputs` becomes an output: low for 20 ms at probe
     * (pulsing active-low resets), then these levels. Bit n is pin n, pins
     * 10-17 are bits 8-15. After an ESP restart, with the chip still set
     * up, its outputs stay as they were instead. */
    uint16_t levels;
    /* Pins left as inputs: lines other chips drive, such as interrupts. */
    uint16_t inputs;
    /* Allow clients to switch an input to an output on first write. */
    bool dynamic_outputs;
} xl9555_config_t;

extern const hal_driver_t xl9555_driver;
