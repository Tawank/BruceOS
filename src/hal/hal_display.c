#include "hal_display.h"

static const hal_display_api_t *hal_display__api(const hal_device_t *device) {
    if (!hal_device_ready(device) || device->driver->class_id != HAL_CLASS_DISPLAY) return NULL;
    return device->driver->api;
}

void hal_display_set_callbacks(const hal_device_t *device, const hal_display_callbacks_t *callbacks) {
    const hal_display_api_t *api = hal_display__api(device);
    if (api != NULL) api->set_callbacks(device, callbacks);
}

bruce_result_t
hal_display_draw(const hal_device_t *device, int x0, int y0, int x1, int y1, const uint16_t *pixels) {
    const hal_display_api_t *api = hal_display__api(device);
    return api != NULL ? api->draw(device, x0, y0, x1, y1, pixels) : BRUCE_ERR_NOT_FOUND;
}

void hal_display_set_rotation(const hal_device_t *device, uint8_t rotation) {
    const hal_display_api_t *api = hal_display__api(device);
    if (api != NULL) api->set_rotation(device, rotation & 3);
}

bruce_result_t hal_display_invert(const hal_device_t *device, bool invert) {
    const hal_display_api_t *api = hal_display__api(device);
    return api != NULL ? api->invert(device, invert) : BRUCE_ERR_NOT_FOUND;
}

bruce_result_t hal_display_set_enabled(const hal_device_t *device, bool enabled) {
    const hal_display_api_t *api = hal_display__api(device);
    return api != NULL ? api->set_enabled(device, enabled) : BRUCE_ERR_NOT_FOUND;
}

void hal_display_frame_ready(const hal_device_t *device) {
    const hal_display_api_t *api = hal_display__api(device);
    if (api != NULL && api->frame_ready != NULL) api->frame_ready(device);
}

void hal_display_full_refresh(const hal_device_t *device) {
    const hal_display_api_t *api = hal_display__api(device);
    if (api != NULL && api->full_refresh != NULL) api->full_refresh(device);
}

bruce_result_t hal_display_wait_shown(const hal_device_t *device, uint32_t timeout_ms) {
    const hal_display_api_t *api = hal_display__api(device);
    if (api == NULL) return BRUCE_ERR_NOT_FOUND;
    return api->wait_shown != NULL ? api->wait_shown(device, timeout_ms) : BRUCE_OK;
}

void hal_display_freeze(const hal_device_t *device, bool frozen) {
    const hal_display_api_t *api = hal_display__api(device);
    if (api != NULL && api->freeze != NULL) api->freeze(device, frozen);
}

uint32_t hal_display_transfer_caps(const hal_device_t *device) {
    const hal_display_api_t *api = hal_display__api(device);
    return api != NULL ? api->transfer_caps : 0;
}
