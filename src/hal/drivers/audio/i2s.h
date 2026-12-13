#pragma once

#include "hal/hal.h"

/* Use bclk, lrclk and data SoC pins, plus mclk if wired. The ES8311
 * driver also takes an I2C bus and address from the board device. */
extern const hal_driver_t i2s_audio_driver;
extern const hal_driver_t es8311_audio_driver;
