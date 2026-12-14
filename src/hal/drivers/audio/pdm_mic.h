#pragma once

#include "hal/hal.h"

/* A PDM microphone on the SoC pins clock and data. It may share its clock
 * pin with an I2S speaker (the Cardputer): then only one runs at a time. */
typedef struct {
    uint8_t gain; /* Multiplies the samples, which are quiet. No config: 4. */
} pdm_mic_config_t;

extern const hal_driver_t pdm_mic_driver;
