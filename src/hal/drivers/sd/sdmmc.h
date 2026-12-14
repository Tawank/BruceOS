#pragma once

#include "hal/hal.h"
#include "sdkconfig.h"

/* An SD card on SDMMC slot 0 with all four data lines, faster than SPI.
 * Pins (SoC): "clk", "cmd", "d0".."d3". Not there when ESP-Hosted's Wi-Fi
 * coprocessor has slot 0. */
#if CONFIG_SOC_SDMMC_HOST_SUPPORTED && !CONFIG_ESP_HOSTED_SDIO_SLOT_0
extern const hal_driver_t sd_mmc_driver;
#endif
