#include "hal_led_strip.h"

static bool hal_led_strip__is(const hal_device_t *device) {
    return hal_device_ready(device) && device->driver->class_id == HAL_CLASS_LED_STRIP;
}

size_t hal_led_strip_count(const hal_device_t *device) {
    if (!hal_led_strip__is(device)) return 0;
    const hal_led_strip_api_t *api = device->driver->api;
    return api->count(device);
}

bruce_result_t hal_led_strip_show(const hal_device_t *device, const uint8_t *rgb, size_t count) {
    if (!hal_led_strip__is(device)) return BRUCE_ERR_NOT_FOUND;
    if (rgb == NULL && count > 0) return BRUCE_ERR_INVALID_ARGUMENT;
    const hal_led_strip_api_t *api = device->driver->api;
    return api->show(device, rgb, count);
}
