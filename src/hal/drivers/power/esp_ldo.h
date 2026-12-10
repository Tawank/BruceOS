#pragma once

#include "hal/hal.h"

/* One of the ESP32-P4's on-chip LDOs (VO1-VO4), switched on at probe and
 * held for good, like a hog: the supply of a block of pins or a PHY that
 * has no other way on, such as the MIPI D-PHY (VDD_MIPI_DPHY) or the bank
 * an SD card sits on. VO1 and VO2 feed flash and PSRAM; boards use VO3/VO4. */
typedef struct {
    uint8_t channel;     /* 1-4: LDO_VO1..LDO_VO4. */
    uint16_t voltage_mv;
} esp_ldo_config_t;

extern const hal_driver_t esp_ldo_driver;
