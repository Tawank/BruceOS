#include "hal_ir.h"

static const hal_ir_api_t *hal_ir__api(const hal_device_t *device) {
    if (!hal_device_ready(device) || device->driver == NULL || device->driver->class_id != HAL_CLASS_IR)
        return NULL;
    return device->driver->api;
}

bruce_result_t hal_ir_transmit(
    const hal_device_t *device, const rmt_symbol_word_t *symbols, size_t count, uint32_t carrier_hz,
    float duty_cycle, uint8_t repeats
) {
    const hal_ir_api_t *api = hal_ir__api(device);
    return api != NULL ? api->transmit(device, symbols, count, carrier_hz, duty_cycle, repeats)
                       : BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t hal_ir_receive(
    const hal_device_t *device, uint32_t timeout_ms, rmt_symbol_word_t *out_symbols, size_t capacity,
    size_t *out_count
) {
    const hal_ir_api_t *api = hal_ir__api(device);
    return api != NULL ? api->receive(device, timeout_ms, out_symbols, capacity, out_count)
                       : BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t hal_ir_listen_start(const hal_device_t *device) {
    const hal_ir_api_t *api = hal_ir__api(device);
    return api != NULL && api->listen_start != NULL ? api->listen_start(device) : BRUCE_ERR_UNSUPPORTED;
}

bruce_result_t hal_ir_listen_take(
    const hal_device_t *device, rmt_symbol_word_t *out_symbols, size_t capacity, size_t *out_count
) {
    const hal_ir_api_t *api = hal_ir__api(device);
    return api != NULL && api->listen_take != NULL ? api->listen_take(device, out_symbols, capacity, out_count)
                                                   : BRUCE_ERR_UNSUPPORTED;
}

void hal_ir_listen_stop(const hal_device_t *device) {
    const hal_ir_api_t *api = hal_ir__api(device);
    if (api != NULL && api->listen_stop != NULL) api->listen_stop(device);
}
