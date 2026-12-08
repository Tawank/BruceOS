#pragma once

#include "hal.h"

#define HAL_RF_BANDS_MAX 3
#define HAL_RF_FRAME_GAP_US 30000 /* Quiet this long ends a received frame (rf receive). */

/* A range the radio tunes, in kHz. */
typedef struct {
    uint32_t min_khz;
    uint32_t max_khz;
} hal_rf_band_t;

/* Operations of a HAL_CLASS_RF driver (a sub-GHz transceiver); `rssi`,
 * `capture` and `transmit` between hal_device_get() and put(). */
typedef struct {
    size_t (*bands)(const hal_device_t *device, const hal_rf_band_t **out_bands);
    /* Receives on `frequency_khz` and measures the signal there. */
    bruce_result_t (*rssi)(const hal_device_t *device, uint32_t frequency_khz, int16_t *out_dbm);
    /* Receives on `frequency_khz` and measures the signal `count` times,
     * `period_us` apart, in dBm: the on/off pulses of a remote. */
    bruce_result_t (*capture)(const hal_device_t *device, uint32_t frequency_khz, uint32_t period_us, int8_t *out_dbm,
                              size_t count);
    /* Optional. Sends `pulses` (in us: on positive, off negative, as a
     * remote's) on `frequency_khz` as OOK, `repeat` times; returns once
     * they're sent. Receiving needs tuning again afterwards. */
    /* Optional, for a radio with a data output: receives on `frequency_khz`
     * and records the demodulated data's edges, hardware-timed, as a remote's
     * pulses (us: on positive, off negative), until the data has been quiet
     * for HAL_RF_FRAME_GAP_US or `max` are in. Waits up to `wait_ms` for a
     * frame to end: BRUCE_ERR_TIMEOUT when none did, and an unfinished one
     * goes on into the next call. `out_peak_dbm`: the strongest signal
     * measured meanwhile. */
    bruce_result_t (*receive)(const hal_device_t *device, uint32_t frequency_khz, uint32_t wait_ms,
                              int32_t *out_pulses, size_t max, size_t *out_count, int8_t *out_peak_dbm);
    bruce_result_t (*transmit)(const hal_device_t *device, uint32_t frequency_khz, const int32_t *pulses,
                               size_t count, uint8_t repeat);
} hal_rf_api_t;

/* The bands `device` tunes; 0 when it isn't an RF device. */
size_t hal_rf_bands(const hal_device_t *device, const hal_rf_band_t **out_bands);
bool hal_rf_tunes(const hal_device_t *device, uint32_t frequency_khz);
bruce_result_t hal_rf_rssi(const hal_device_t *device, uint32_t frequency_khz, int16_t *out_dbm);
bruce_result_t hal_rf_capture(const hal_device_t *device, uint32_t frequency_khz, uint32_t period_us, int8_t *out_dbm,
                              size_t count);
/* BRUCE_ERR_UNSUPPORTED when the driver (or its wiring) can't send. */
bruce_result_t hal_rf_transmit(
    const hal_device_t *device, uint32_t frequency_khz, const int32_t *pulses, size_t count, uint8_t repeat
);
/* BRUCE_ERR_UNSUPPORTED when the driver (or its wiring) has no data output. */
bruce_result_t hal_rf_receive(const hal_device_t *device, uint32_t frequency_khz, uint32_t wait_ms, int32_t *out_pulses,
                              size_t max, size_t *out_count, int8_t *out_peak_dbm);
