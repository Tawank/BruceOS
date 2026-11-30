#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Turns a stream of signal readings into a remote's on/off pulses: on
 * above the noise floor, off below it, a burst from the first on until
 * the signal stays off. */
typedef struct {
    int32_t *pulses; /* On times positive, off times negative, in us. */
    size_t max;
    size_t count;
    uint32_t sample_us;
    int32_t floor_x16; /* The noise floor in 1/16 dB. */
    int8_t peak_dbm;
    bool active;
    bool on;
    uint32_t run_us;
} rf_detect_t;

void rf_detect__init(rf_detect_t *detect, int32_t *pulses, size_t max, uint32_t sample_us);

/* Takes one reading; true when it ended a burst, which stays in `pulses`
 * until the next call. */
bool rf_detect__feed(rf_detect_t *detect, int dbm);

/* `us` went by without readings: the signal is taken to have stayed as it was. */
bool rf_detect__hold(rf_detect_t *detect, uint32_t us);

int rf_detect__floor(const rf_detect_t *detect);
