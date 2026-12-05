#pragma once

#include "hal.h"

/* Operations of a HAL_CLASS_LED driver. */
typedef struct {
    bruce_result_t (*set)(const hal_device_t *device, uint8_t brightness); /* 0 off, 255 full. */
    /* Optional: gets there over `duration_ms` without blocking. */
    bruce_result_t (*fade)(const hal_device_t *device, uint8_t brightness, uint32_t duration_ms);
} hal_led_api_t;

bruce_result_t hal_led_set(const hal_device_t *device, uint8_t brightness);
/* Fades where the driver can, else sets it at once. */
bruce_result_t hal_led_fade(const hal_device_t *device, uint8_t brightness, uint32_t duration_ms);
