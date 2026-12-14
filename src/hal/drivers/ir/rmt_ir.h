#pragma once

#include "hal/hal.h"

/* An infrared LED and/or demodulating receiver (TSOP and the like, output
 * low on a mark) timed by the RMT. Pins (SoC): "tx", "rx"; at least one. */
extern const hal_driver_t rmt_ir_driver;
