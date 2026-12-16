#pragma once

#include "driver/rmt_types.h"
#include "hal.h"

/* Operations of a HAL_CLASS_IR driver. Signals are RMT symbols in us, level 1
 * a mark (light on), both ways. Protocols are Core's (src/core/ir). */
typedef struct {
    bruce_result_t (*transmit)(
        const hal_device_t *device, const rmt_symbol_word_t *symbols, size_t count, uint32_t carrier_hz,
        float duty_cycle, uint8_t repeats
    );
    bruce_result_t (*receive)(
        const hal_device_t *device, uint32_t timeout_ms, rmt_symbol_word_t *out_symbols, size_t capacity,
        size_t *out_count
    );
    /* Optional: a receiver kept on between calls, for a screen that shows
     * signals as they come. take() doesn't wait: BRUCE_ERR_TIMEOUT when
     * nothing was heard since. */
    bruce_result_t (*listen_start)(const hal_device_t *device);
    bruce_result_t (*listen_take)(
        const hal_device_t *device, rmt_symbol_word_t *out_symbols, size_t capacity, size_t *out_count
    );
    void (*listen_stop)(const hal_device_t *device);
} hal_ir_api_t;

/* Sends `symbols` 1 + `repeats` times on a carrier (0 Hz: none); returns once
 * they're sent. BRUCE_ERR_UNSUPPORTED without a transmitter. */
bruce_result_t hal_ir_transmit(
    const hal_device_t *device, const rmt_symbol_word_t *symbols, size_t count, uint32_t carrier_hz,
    float duty_cycle, uint8_t repeats
);
/* Waits for one signal. BRUCE_ERR_UNSUPPORTED without a receiver,
 * BRUCE_ERR_RESOURCE_LIMIT when the signal fills `out_symbols`. */
bruce_result_t hal_ir_receive(
    const hal_device_t *device, uint32_t timeout_ms, rmt_symbol_word_t *out_symbols, size_t capacity,
    size_t *out_count
);
/* Keeps the receiver on until hal_ir_listen_stop(). BRUCE_ERR_UNSUPPORTED
 * without a receiver, or a driver that can't. */
bruce_result_t hal_ir_listen_start(const hal_device_t *device);
/* The next signal heard, without waiting: BRUCE_ERR_TIMEOUT when none,
 * BRUCE_ERR_RESOURCE_LIMIT when it filled `out_symbols` (the start is kept). */
bruce_result_t hal_ir_listen_take(
    const hal_device_t *device, rmt_symbol_word_t *out_symbols, size_t capacity, size_t *out_count
);
void hal_ir_listen_stop(const hal_device_t *device);
