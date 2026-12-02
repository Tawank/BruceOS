#include "rf_detect.h"

#include <stdlib.h>

#define RF_DETECT_ON_DB 15         /* Above the floor that counts as on. */
#define RF_DETECT_PEAK_DB 12       /* In a burst, this far under its peak still counts as on. */
#define RF_DETECT_HYSTERESIS_DB 4  /* Below the threshold before on turns off. */
#define RF_DETECT_MIN_RUN 2        /* Readings; shorter runs are glitches. */
#define RF_DETECT_END_US 30000     /* Off this long ends the burst. */
#define RF_DETECT_MAX_ON_US 100000 /* On this long is a carrier, not a remote. */
#define RF_DETECT_MIN_PULSES 16
#define RF_DETECT_CARRIER_DUTY 85  /* % of the time on; above, a carrier that flickers, not a remote. */
#define RF_DETECT_CARRIER_DB 6     /* A carrier's floor: this far under its peak. */
#define RF_DETECT_FLOOR_START_DBM -100

void rf_detect__init(rf_detect_t *detect, int32_t *pulses, size_t max, uint32_t sample_us) {
    *detect = (rf_detect_t){
        .pulses = pulses, .max = max, .sample_us = sample_us, .floor_x16 = RF_DETECT_FLOOR_START_DBM * 16
    };
}

int rf_detect__floor(const rf_detect_t *detect) { return detect->floor_x16 / 16; }

/* The average quiet reading. Quiet readings swing 20 dB and more; a floor
 * that fell fast to each low one sat under the noise, and the noise's
 * peaks counted as signals. */
static void rf_detect__track_floor(rf_detect_t *detect, int dbm) {
    detect->floor_x16 += (dbm * 16 - detect->floor_x16) / 64;
}

/* In a burst, near its peak: the radio's reading falls slowly once the
 * signal stops, and halfway down to the floor took longer than a remote's
 * shortest gap (170 us), so two pulses ran into one. */
static int rf_detect__threshold(const rf_detect_t *detect) {
    int threshold = rf_detect__floor(detect) + RF_DETECT_ON_DB;
    int near_peak = detect->peak_dbm - RF_DETECT_PEAK_DB;
    return detect->active && near_peak > threshold ? near_peak : threshold;
}

static void rf_detect__reset(rf_detect_t *detect) {
    detect->active = false;
    detect->on = false;
    detect->run_us = 0;
}

/* A carrier is no signal: it becomes the floor, so only what's louder
 * than it counts, and the floor falls back once it's gone. */
static void rf_detect__carrier(rf_detect_t *detect) {
    detect->floor_x16 = (detect->peak_dbm - RF_DETECT_CARRIER_DB) * 16;
    rf_detect__reset(detect);
    detect->count = 0;
}

/* Remotes are on about half the time; something on nearly all the time,
 * with short dips, is a carrier. The last run (the end, or where the
 * burst was cut) doesn't count. */
static bool rf_detect__is_carrier(const rf_detect_t *detect) {
    uint64_t on_us = 0, all_us = 0;
    for (size_t i = 0; i + 1 < detect->count; ++i) {
        uint32_t us = (uint32_t)abs(detect->pulses[i]);
        all_us += us;
        if (detect->pulses[i] > 0) on_us += us;
    }
    return all_us > 0 && on_us * 100 > all_us * RF_DETECT_CARRIER_DUTY;
}

static bool rf_detect__finish(rf_detect_t *detect) {
    detect->pulses[detect->count++] = detect->on ? (int32_t)detect->run_us : -(int32_t)detect->run_us;
    if (rf_detect__is_carrier(detect)) {
        rf_detect__carrier(detect);
        return false;
    }
    rf_detect__reset(detect);
    if (detect->count >= RF_DETECT_MIN_PULSES) return true;
    detect->count = 0;
    return false;
}

static bool rf_detect__step(rf_detect_t *detect, bool on, uint32_t us) {
    if (on == detect->on) {
        detect->run_us += us;
    } else if (detect->run_us < RF_DETECT_MIN_RUN * detect->sample_us && detect->count > 0) {
        /* A glitch: the pulse before it goes on. */
        detect->run_us = (uint32_t)abs(detect->pulses[--detect->count]) + detect->run_us + us;
        detect->on = on;
    } else {
        detect->pulses[detect->count++] = detect->on ? (int32_t)detect->run_us : -(int32_t)detect->run_us;
        detect->run_us = us;
        detect->on = on;
    }
    if (!detect->on && detect->run_us >= RF_DETECT_END_US) return rf_detect__finish(detect);
    if (detect->on && detect->run_us >= RF_DETECT_MAX_ON_US) {
        rf_detect__carrier(detect);
        return false;
    }
    return detect->count + 1 >= detect->max && rf_detect__finish(detect);
}

bool rf_detect__feed(rf_detect_t *detect, int dbm) {
    int threshold = rf_detect__threshold(detect);
    bool on = dbm >= (detect->on ? threshold - RF_DETECT_HYSTERESIS_DB : threshold);
    if (!detect->active) {
        /* Every reading between bursts, so a steady carrier becomes the floor. */
        rf_detect__track_floor(detect, dbm);
        if (!on) return false;
        detect->active = true;
        detect->on = true;
        detect->count = 0;
        detect->run_us = detect->sample_us;
        detect->peak_dbm = (int8_t)dbm;
        return false;
    }
    if (on && dbm > detect->peak_dbm) detect->peak_dbm = (int8_t)dbm;
    return rf_detect__step(detect, on, detect->sample_us);
}

bool rf_detect__hold(rf_detect_t *detect, uint32_t us) {
    return detect->active && rf_detect__step(detect, detect->on, us);
}
