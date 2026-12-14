#pragma once

#include "hal/hal.h"

/* Nordic nRF24L01+ 2.4 GHz radio on SPI. Pins (SoC): "cs", "ce". They are
 * left alone until the first use: a board version without the radio may have
 * them free for something else. */
extern const hal_driver_t nrf24l01_driver;
