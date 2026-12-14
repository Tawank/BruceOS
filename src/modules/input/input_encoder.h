#pragma once

#include <stdbool.h>

/* The board's rotary encoder (HAL_CLASS_ENCODER, e.g. M5Stack DinMeter),
 * as a PREV or NEXT press per detent. Does nothing without one. */
void input_encoder__poll(void);
/* True with an encoder: it has no interrupt and must be polled. */
bool input_encoder__busy(void);
