#pragma once

#include "hal/hal_touch.h"

/* Goodix GT9895 (Berlin series) touch controller on I2C (0x5D or 0x14).
 * Pins: "reset" (optional). Set up on the first read once it has booted:
 * it finds its touch report through the firmware's runtime info. Reports
 * are events, as Linux's goodix_berlin driver reads them: a finger stays
 * down until a report says it lifted, however often it is polled. */
typedef struct {
    /* The range the controller reports in, scaled to width x height (the
     * screen at the panel's own orientation) before `orientation`. */
    uint16_t raw_width, raw_height;
    uint16_t width, height;
    hal_touch_orientation_t orientation;
    /* The display's margin (mipi_dsi_config_t): taken off after
     * `orientation`, so points land on the screen drawn inside it. */
    uint16_t margin;
} gt9895_config_t;

extern const hal_driver_t gt9895_driver;
