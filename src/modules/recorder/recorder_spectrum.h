#pragma once

#include <stddef.h>
#include <stdint.h>

#define RECORDER_SPECTRUM__SIZE 256u
#define RECORDER_SPECTRUM__BARS 24u

/* The loudness of the latest samples by pitch, from 125 Hz to 8 kHz. */
typedef struct {
    uint8_t level[RECORDER_SPECTRUM__BARS]; /* 0 to 100 */
    /* The rest belongs to recorder_spectrum.c. */
    int16_t recent[RECORDER_SPECTRUM__SIZE];
    size_t position;
    float sine[RECORDER_SPECTRUM__SIZE];
    float real[RECORDER_SPECTRUM__SIZE];
    float imaginary[RECORDER_SPECTRUM__SIZE];
    uint8_t edge[RECORDER_SPECTRUM__BARS + 1u];
} recorder_spectrum_t;

void recorder_spectrum__init(recorder_spectrum_t *spectrum);
void recorder_spectrum__add(recorder_spectrum_t *spectrum, const int16_t *samples, size_t frames);
/* Recomputes the levels. They jump up and sink slowly. */
void recorder_spectrum__update(recorder_spectrum_t *spectrum);
