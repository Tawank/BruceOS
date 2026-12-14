#include "hal_nrf24.h"

/* The driver's operations, once the chip has answered. */
static bruce_result_t hal_nrf24__open(const hal_device_t *device, const hal_nrf24_api_t **out_api) {
    if (!hal_device_ready(device) || device->driver == NULL || device->driver->class_id != HAL_CLASS_NRF24)
        return BRUCE_ERR_UNSUPPORTED;
    *out_api = device->driver->api;
    return (*out_api)->check(device);
}

bruce_result_t hal_nrf24_check(const hal_device_t *device) {
    const hal_nrf24_api_t *api;
    return hal_nrf24__open(device, &api);
}

bruce_result_t hal_nrf24_set_channel(const hal_device_t *device, uint8_t channel) {
    const hal_nrf24_api_t *api;
    bruce_result_t result = hal_nrf24__open(device, &api);
    return result == BRUCE_OK ? api->set_channel(device, channel) : result;
}

bruce_result_t hal_nrf24_get_channel(const hal_device_t *device, uint8_t *out_channel) {
    const hal_nrf24_api_t *api;
    bruce_result_t result = hal_nrf24__open(device, &api);
    return result == BRUCE_OK ? api->get_channel(device, out_channel) : result;
}

bruce_result_t hal_nrf24_scan(
    const hal_device_t *device, uint8_t first_channel, size_t channel_count, uint8_t samples,
    uint8_t *out_activity
) {
    const hal_nrf24_api_t *api;
    bruce_result_t result = hal_nrf24__open(device, &api);
    return result == BRUCE_OK ? api->scan(device, first_channel, channel_count, samples, out_activity)
                              : result;
}
