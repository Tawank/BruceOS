#include "hal_rf.h"

static const hal_rf_api_t *hal_rf__api(const hal_device_t *device) {
    if (!hal_device_ready(device) || device->driver == NULL || device->driver->class_id != HAL_CLASS_RF) return NULL;
    return device->driver->api;
}

size_t hal_rf_bands(const hal_device_t *device, const hal_rf_band_t **out_bands) {
    const hal_rf_api_t *api = hal_rf__api(device);
    if (api == NULL) return 0;
    return api->bands(device, out_bands);
}

bool hal_rf_tunes(const hal_device_t *device, uint32_t frequency_khz) {
    const hal_rf_band_t *bands = NULL;
    size_t count = hal_rf_bands(device, &bands);
    for (size_t i = 0; i < count; ++i) {
        if (frequency_khz >= bands[i].min_khz && frequency_khz <= bands[i].max_khz) return true;
    }
    return false;
}

bruce_result_t hal_rf_rssi(const hal_device_t *device, uint32_t frequency_khz, int16_t *out_dbm) {
    const hal_rf_api_t *api = hal_rf__api(device);
    if (api == NULL) return BRUCE_ERR_NOT_FOUND;
    if (out_dbm == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!hal_rf_tunes(device, frequency_khz)) return BRUCE_ERR_INVALID_ARGUMENT;
    return api->rssi(device, frequency_khz, out_dbm);
}

bruce_result_t hal_rf_capture(const hal_device_t *device, uint32_t frequency_khz, uint32_t period_us, int8_t *out_dbm,
                              size_t count) {
    const hal_rf_api_t *api = hal_rf__api(device);
    if (api == NULL) return BRUCE_ERR_NOT_FOUND;
    if (api->capture == NULL) return BRUCE_ERR_UNSUPPORTED;
    if (out_dbm == NULL || count == 0) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!hal_rf_tunes(device, frequency_khz)) return BRUCE_ERR_INVALID_ARGUMENT;
    return api->capture(device, frequency_khz, period_us, out_dbm, count);
}

bruce_result_t hal_rf_transmit(
    const hal_device_t *device, uint32_t frequency_khz, const int32_t *pulses, size_t count, uint8_t repeat
) {
    const hal_rf_api_t *api = hal_rf__api(device);
    if (api == NULL) return BRUCE_ERR_NOT_FOUND;
    if (api->transmit == NULL) return BRUCE_ERR_UNSUPPORTED;
    if (pulses == NULL || count == 0 || repeat == 0) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!hal_rf_tunes(device, frequency_khz)) return BRUCE_ERR_INVALID_ARGUMENT;
    return api->transmit(device, frequency_khz, pulses, count, repeat);
}

bruce_result_t hal_rf_receive(const hal_device_t *device, uint32_t frequency_khz, uint32_t wait_ms, int32_t *out_pulses,
                              size_t max, size_t *out_count, int8_t *out_peak_dbm) {
    const hal_rf_api_t *api = hal_rf__api(device);
    if (api == NULL) return BRUCE_ERR_NOT_FOUND;
    if (api->receive == NULL) return BRUCE_ERR_UNSUPPORTED;
    if (out_pulses == NULL || max == 0 || out_count == NULL || out_peak_dbm == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!hal_rf_tunes(device, frequency_khz)) return BRUCE_ERR_INVALID_ARGUMENT;
    return api->receive(device, frequency_khz, wait_ms, out_pulses, max, out_count, out_peak_dbm);
}
