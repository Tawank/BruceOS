#pragma once

#include "hal.h"

/* Operations of a HAL_CLASS_LED_STRIP driver: a chain of addressable RGB LEDs. */
typedef struct {
    size_t (*count)(const hal_device_t *device);
    /* `rgb`: red, green and blue per LED, from the first; LEDs past `count` go dark. */
    bruce_result_t (*show)(const hal_device_t *device, const uint8_t *rgb, size_t count);
} hal_led_strip_api_t;

/* 0 when `device` isn't a ready LED strip. */
size_t hal_led_strip_count(const hal_device_t *device);
bruce_result_t hal_led_strip_show(const hal_device_t *device, const uint8_t *rgb, size_t count);
