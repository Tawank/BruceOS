#pragma once

#include "hal/hal.h"

/* WS2812B addressable RGB LEDs (green-red-blue on the wire) chained on the
 * SoC "data" pin, clocked out by an RMT transmit channel. */
typedef struct {
    uint16_t count; /* LEDs in the chain. */
} ws2812_config_t;

extern const hal_driver_t ws2812_driver;
