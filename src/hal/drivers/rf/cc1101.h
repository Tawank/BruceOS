#pragma once

#include "hal/hal.h"

/* TI CC1101 sub-GHz transceiver on SPI, set up for OOK (remotes) as the
 * original Bruce firmware does. Pins: "cs" (SoC; the driver drives it for
 * the power-on reset sequence); optional "gdo0" (SoC: the demodulated data,
 * whose edges the RMT times for hal_rf_receive, and the data to send;
 * without it, no receive or transmit), "gdo2" (SoC; held as an input),
 * "band0" and "band1" (an antenna/filter switch). Rails: its power, on only
 * while in use. */
extern const hal_driver_t cc1101_driver;

/* The driver's bands, in order. */
enum { CC1101_BAND_315, CC1101_BAND_433, CC1101_BAND_868, CC1101_BAND_COUNT };

/* Optional. For each band, the switch pins to set before tuning into it:
 * bit 0 makes "band0" active, bit 1 "band1". */
typedef struct {
    uint8_t band_select[CC1101_BAND_COUNT];
} cc1101_config_t;
