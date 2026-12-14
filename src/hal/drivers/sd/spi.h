#pragma once

#include "hal/hal.h"

/* An SD card on a HAL_SPI_MASTER bus, which other chips may share. Pin: "cs" (SoC). */
typedef struct {
    uint32_t max_freq_khz;
} sd_spi_config_t;

/* `.config` is optional: 20 MHz without one. */
extern const hal_driver_t sd_spi_driver;
