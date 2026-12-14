#include "recorder_spectrum.h"

#include <math.h>
#include <string.h>

#define SIZE RECORDER_SPECTRUM__SIZE
#define BARS RECORDER_SPECTRUM__BARS
#define RECORDER_SPECTRUM__BITS 8
#define RECORDER_SPECTRUM__FIRST_BIN 2
#define RECORDER_SPECTRUM__FLOOR_DB (-75.0f)
#define RECORDER_SPECTRUM__RANGE_DB 60.0f
#define RECORDER_SPECTRUM__SINK 6

void recorder_spectrum__init(recorder_spectrum_t *spectrum) {
    memset(spectrum, 0, sizeof(*spectrum));
    for (size_t i = 0; i < SIZE; ++i) spectrum->sine[i] = sinf(2.0f * (float)M_PI * (float)i / (float)SIZE);
    /* Equal steps in pitch, each at least one bin wide. */
    const float octaves = log10f((float)(SIZE / 2u) / RECORDER_SPECTRUM__FIRST_BIN);
    spectrum->edge[0] = RECORDER_SPECTRUM__FIRST_BIN;
    for (size_t i = 1; i <= BARS; ++i) {
        float exact = RECORDER_SPECTRUM__FIRST_BIN * powf(10.0f, octaves * (float)i / (float)BARS);
        uint8_t next = (uint8_t)(spectrum->edge[i - 1u] + 1u);
        spectrum->edge[i] = exact > next ? (uint8_t)(exact + 0.5f) : next;
    }
}

void recorder_spectrum__add(recorder_spectrum_t *spectrum, const int16_t *samples, size_t frames) {
    for (size_t i = 0; i < frames; ++i) {
        spectrum->recent[spectrum->position] = samples[i];
        spectrum->position = (spectrum->position + 1u) % SIZE;
    }
}

static float recorder_spectrum__cosine(const recorder_spectrum_t *spectrum, size_t index) {
    return spectrum->sine[(index + SIZE / 4u) % SIZE];
}

/* Windows the samples, oldest first, into bit-reversed order. */
static void recorder_spectrum__load(recorder_spectrum_t *spectrum) {
    for (size_t i = 0; i < SIZE; ++i) {
        size_t reversed = 0;
        for (int bit = 0; bit < RECORDER_SPECTRUM__BITS; ++bit) reversed |= ((i >> bit) & 1u) << (RECORDER_SPECTRUM__BITS - 1 - bit);
        float window = 0.5f - 0.5f * recorder_spectrum__cosine(spectrum, i);
        spectrum->real[reversed] = window * (float)spectrum->recent[(spectrum->position + i) % SIZE] / 32768.0f;
        spectrum->imaginary[reversed] = 0.0f;
    }
}

static void recorder_spectrum__transform(recorder_spectrum_t *spectrum) {
    float *real = spectrum->real, *imaginary = spectrum->imaginary;
    for (size_t half = 1; half < SIZE; half *= 2u) {
        size_t step = SIZE / (half * 2u);
        for (size_t k = 0; k < half; ++k) {
            float cosine = recorder_spectrum__cosine(spectrum, k * step), sine = -spectrum->sine[k * step];
            for (size_t a = k; a < SIZE; a += half * 2u) {
                size_t b = a + half;
                float r = real[b] * cosine - imaginary[b] * sine;
                float i = real[b] * sine + imaginary[b] * cosine;
                real[b] = real[a] - r;
                imaginary[b] = imaginary[a] - i;
                real[a] += r;
                imaginary[a] += i;
            }
        }
    }
}

void recorder_spectrum__update(recorder_spectrum_t *spectrum) {
    recorder_spectrum__load(spectrum);
    recorder_spectrum__transform(spectrum);
    /* A full-scale tone reaches a quarter of SIZE through the window. */
    const float full = (float)(SIZE / 4u) * (float)(SIZE / 4u);
    for (size_t bar = 0; bar < BARS; ++bar) {
        float loudest = 1e-12f;
        for (size_t bin = spectrum->edge[bar]; bin < spectrum->edge[bar + 1u]; ++bin) {
            float power = (spectrum->real[bin] * spectrum->real[bin] +
                           spectrum->imaginary[bin] * spectrum->imaginary[bin]) / full;
            if (power > loudest) loudest = power;
        }
        float level = (10.0f * log10f(loudest) - RECORDER_SPECTRUM__FLOOR_DB) * 100.0f / RECORDER_SPECTRUM__RANGE_DB;
        int value = level <= 0.0f ? 0 : level >= 100.0f ? 100 : (int)level;
        int sunk = spectrum->level[bar] - RECORDER_SPECTRUM__SINK;
        spectrum->level[bar] = (uint8_t)(value > sunk ? value : sunk);
    }
}
