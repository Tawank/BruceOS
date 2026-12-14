#pragma once

#include "hal.h"

/* Operations of a HAL_CLASS_NRF24 driver: an nRF24's 2.4 GHz channels
 * (0-125, 1 MHz each from 2400 MHz). One caller at a time (Core's lock). */
typedef struct {
    bruce_result_t (*check)(const hal_device_t *device);
    bruce_result_t (*set_channel)(const hal_device_t *device, uint8_t channel);
    bruce_result_t (*get_channel)(const hal_device_t *device, uint8_t *out_channel);
    bruce_result_t (*scan)(
        const hal_device_t *device, uint8_t first_channel, size_t channel_count, uint8_t samples,
        uint8_t *out_activity
    );
} hal_nrf24_api_t;

/* Each returns BRUCE_ERR_UNSUPPORTED when the board has no such device and
 * BRUCE_ERR_NOT_FOUND when the chip doesn't answer. */
bruce_result_t hal_nrf24_check(const hal_device_t *device);
bruce_result_t hal_nrf24_set_channel(const hal_device_t *device, uint8_t channel);
bruce_result_t hal_nrf24_get_channel(const hal_device_t *device, uint8_t *out_channel);
/* Counts, for each channel, how many of `samples` looks found a signal. */
bruce_result_t hal_nrf24_scan(
    const hal_device_t *device, uint8_t first_channel, size_t channel_count, uint8_t samples,
    uint8_t *out_activity
);
