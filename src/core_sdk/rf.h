#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

/**
 * @brief Sub-GHz radio modules (SX1262, CC1101...) the board has.
 *
 * Any app can list the modules; one at a time holds a module between
 * rf__open() and rf__close() (or its exit) to use it.
 */

#define BRUCE_RF_NAME_MAX 16
#define BRUCE_RF_BANDS_MAX 3
#define BRUCE_RF_CAPTURE_MAX 8192u
#define BRUCE_RF_CAPTURE_PERIOD_MIN_US 10u

/** A range the module tunes, in kHz. */
typedef struct {
    uint32_t min_khz;
    uint32_t max_khz;
} bruce_rf_band_t;

typedef struct {
    char name[BRUCE_RF_NAME_MAX]; /* The board's name for it, e.g. "lora". */
    char chip[BRUCE_RF_NAME_MAX]; /* Its driver, e.g. "sx1262". */
    bruce_rf_band_t bands[BRUCE_RF_BANDS_MAX];
    uint8_t band_count;
    bool in_use; /* Another process holds it. */
} bruce_rf_module_t;

/** @brief How many RF modules the board has. */
size_t rf__count(void);

/**
 * @brief Describes module `index` (0 to rf__count() - 1).
 */
bruce_result_t rf__info(size_t index, bruce_rf_module_t *out_module);

/**
 * @brief Powers module `index` up for the calling process.
 *
 * BRUCE_ERR_BUSY while another process holds it.
 * @permission rf
 */
bruce_result_t rf__open(size_t index);

/** @brief Lets module `index` go and powers it down. */
bruce_result_t rf__close(size_t index);

/**
 * @brief Receives on `frequency_khz` and measures the signal there, in dBm.
 *
 * Only for the process that opened the module. BRUCE_ERR_INVALID_ARGUMENT
 * when the frequency is outside its bands.
 * @permission rf
 */
bruce_result_t rf__rssi(size_t index, uint32_t frequency_khz, int16_t *out_dbm);

/**
 * @brief Receives on `frequency_khz` and measures the signal `count` times,
 * `period_us` apart, in dBm.
 *
 * Shows a remote's on/off pulses on modules without a data output (SX1262).
 * Blocks for about `count` * `period_us`. Each reading lands in the slot
 * for when it was taken; slots missed while the module couldn't keep up
 * repeat the next reading. Only for the process that opened the module.
 * @param count 1 to BRUCE_RF_CAPTURE_MAX.
 * @param period_us At least BRUCE_RF_CAPTURE_PERIOD_MIN_US.
 * @permission rf
 */
bruce_result_t rf__capture(size_t index, uint32_t frequency_khz, uint32_t period_us, int8_t *out_dbm, size_t count);

#define BRUCE_RF_TRANSMIT_REPEAT_MAX 20u
#define BRUCE_RF_TRANSMIT_PULSE_MAX_US 100000u   /* One on or off time. */
#define BRUCE_RF_TRANSMIT_TOTAL_MAX_US 10000000u /* All of it, repeats included. */

/**
 * @brief Sends `pulses` on `frequency_khz` as OOK (a remote's on/off
 * keying), `repeat` times back to back; returns once they're sent.
 *
 * `pulses` are in us, on positive and off negative, as a burst's: a
 * captured bruce_rf_burst_t replays as it is. For the process that opened
 * the module, or one listening to it (listening pauses meanwhile).
 * BRUCE_ERR_UNSUPPORTED on a module that can't send (an SX1262, or a
 * CC1101 without its GDO0 wired).
 * @param count 1 to BRUCE_RF_BURST_PULSES_MAX.
 * @param repeat 1 to BRUCE_RF_TRANSMIT_REPEAT_MAX.
 * @permission rf
 */
bruce_result_t
rf__transmit(size_t index, uint32_t frequency_khz, const int32_t *pulses, size_t count, uint8_t repeat);

/*
 * Listening: the core receives on one frequency in the background, cuts
 * what it hears into bursts and decodes them. Several processes can listen
 * to a module at once, all on the same frequency, each getting every burst.
 */

#define BRUCE_RF_BURST_PULSES_MAX 512u
#define BRUCE_RF_SWEEP_MAX 16u
#define BRUCE_RF_SAMPLE_US 50u /* How finely bursts are timed. */

/** What a burst decoded to. */
typedef struct {
    char protocol[24]; /* e.g. "Princeton", "Generic-Remote". */
    char details[72];  /* e.g. "24 bit 4455C3 TE 330", "id=23100 cmd=30". */
    uint8_t rcswitch;  /* RCSwitch's protocol number when it decoded it, else 0. */
    uint8_t bits;
    uint16_t pulse_us;
    uint64_t code;
} bruce_rf_code_t;

typedef struct {
    uint32_t frequency_khz;
    uint64_t time_ms; /* runtime__now() when it started. */
    int8_t rssi_dbm;
    int8_t noise_dbm;
    bool decoded;
    bruce_rf_code_t code;
    uint16_t count;
    int32_t pulses[BRUCE_RF_BURST_PULSES_MAX]; /* In us, on positive, off negative. */
} bruce_rf_burst_t;

typedef struct {
    uint32_t frequency_khz;
    /* Measured now and then between bursts, for a spectrum. */
    uint32_t sweep_khz[BRUCE_RF_SWEEP_MAX];
    uint8_t sweep_count;
} bruce_rf_listen_t;

/**
 * @brief One frame of a remote's code, as on/off times for rf__transmit().
 *
 * For the codes Bruce decodes with RCSwitch: `rcswitch` names the protocol,
 * or when 0 `protocol` does as a .sub file writes it ("Princeton",
 * "Holtek_HT12", "RcSwitch_5"); `bits` and `code` are the key, `pulse_us`
 * its TE (0: the protocol's own). Send it a few times, as a remote does.
 * Returns how many times it wrote, 0 when the protocol isn't one of those
 * or the frame doesn't fit `max`.
 */
size_t rf__encode(const bruce_rf_code_t *code, int32_t *out_pulses, size_t max);

/**
 * @brief Starts listening on module `index`, or changes what the caller listens to.
 *
 * BRUCE_ERR_BUSY while another process holds the module with rf__open() or
 * listens to it on another frequency.
 * @permission rf
 */
bruce_result_t rf__listen(size_t index, const bruce_rf_listen_t *config);

/** @brief Stops the caller listening; the module powers down when nobody does. */
bruce_result_t rf__listen_stop(size_t index);

/**
 * @brief Takes the oldest burst heard since the last call.
 *
 * BRUCE_ERR_TIMEOUT when none is waiting. A few wait; older ones are dropped.
 */
bruce_result_t rf__burst_read(size_t index, bruce_rf_burst_t *out_burst);

/**
 * @brief The latest signal on each of the caller's sweep frequencies, in dBm.
 *
 * `out_sweeps` counts the sweeps so far, so a caller can tell a new one.
 * The listening frequency reads the strongest signal since the sweep before.
 */
bruce_result_t rf__sweep_read(size_t index, int8_t *out_dbm, size_t count, uint32_t *out_sweeps);
