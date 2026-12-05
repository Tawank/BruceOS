#pragma once

#include "hal/hal.h"

/* UltraChip UC8253 black-and-white e-paper (e.g. the GDEQ031T10), on an SPI
 * bus. Drawing goes into a 1-bit buffer (dithered) and the panel refreshes
 * from its own task shortly after drawing stops, partially or in full.
 *
 * Pins: "cs", "dc", "reset" (active: held in reset) and "busy" (active:
 * the panel is working; pulled up). Only one per board. */
typedef struct {
    uint16_t width; /* Native, before rotation; a multiple of 8, at most 256. */
    uint16_t height;
} uc8253_config_t;

extern const hal_driver_t uc8253_driver;
