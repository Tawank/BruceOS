#pragma once

#include "hal.h"

#define HAL_RF_BANDS_MAX 3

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
