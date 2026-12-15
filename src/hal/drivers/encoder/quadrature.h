#pragma once

#include "hal/hal_encoder.h"

/* A mechanical rotary encoder on SoC pins "a" and "b", decoded by polling:
 * read it every few milliseconds, or a fast turn's steps are missed. Its
 * push button is an ordinary button. */
typedef struct {
    /* Quadrature steps in one detent: 4 for a typical encoder, 2 for some
     * (both T-Embeds). Too many and a detent needs several turns to count;
     * too few and it counts more than once. */
    uint8_t steps_per_detent;
    /* Detents (clicks) in one full turn; 0 when not known. */
    uint16_t detents_per_turn;
} quadrature_config_t;

extern const hal_driver_t quadrature_driver;
