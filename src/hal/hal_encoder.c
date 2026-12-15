#include "hal_encoder.h"

int hal_encoder_read(const hal_device_t *device) {
    if (!hal_device_ready(device) || device->driver->class_id != HAL_CLASS_ENCODER) return 0;
    const hal_encoder_api_t *api = device->driver->api;
    return api->read(device);
}

uint16_t hal_encoder_detents_per_turn(const hal_device_t *device) {
    if (!hal_device_ready(device) || device->driver->class_id != HAL_CLASS_ENCODER) return 0;
    const hal_encoder_api_t *api = device->driver->api;
    return api->detents_per_turn != NULL ? api->detents_per_turn(device) : 0;
}
