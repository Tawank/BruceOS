#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/process.h"
#include "core_sdk/result.h"

/**
 * @brief UART access.
 *
 * A UART line is a point-to-point stream to a single device, so unlike I2C it
 * cannot be meaningfully shared byte-by-byte between callers. The core owns the
 * controllers; callers get a handle and the core serializes access. Each
 * read/write is atomic against other handles; for a multi-step exchange (send a
 * command, then read its reply) hold the line with uart__acquire()/uart__release()
 * so no other handle can inject bytes in between.
 *
 * Handles belong to the calling process and close automatically on process exit.
 */

#define BRUCE_UART_PORT_AUTO (-1)

typedef struct {
    int port;          /**< BRUCE_UART_PORT_AUTO, a hardware port, or a software port id. */
    int rx;            /**< Receive GPIO (ESP side), or -1 for transmit-only. */
    int tx;            /**< Transmit GPIO (ESP side), or -1 for receive-only. */
    uint32_t baud;     /**< Initial baud rate (8N1). */
    bool software;     /**< Force a bit-banged (RMT) port instead of a hardware controller. */
    int rx_buffer;     /**< Receive buffer size in bytes, or 0 for a default. */
} bruce_uart_config_t;

/**
 * @brief Opens a UART.
 *
 * With BRUCE_UART_PORT_AUTO the core reuses a UART already configured on these
 * pins (board or extmod), else assigns a free hardware controller, else a
 * software port. Handles belong to the calling process.
 *
 * @param config Port, pins and baud.
 * @param out_uart Receives the new handle.
 * @permission gpio
 */
bruce_result_t uart__open(const bruce_uart_config_t *config, bruce_uart_id_t *out_uart);

/**
 * @brief Writes bytes to the UART. Atomic against other handles.
 *
 * @param uart Handle from uart__open().
 * @param data Bytes to send.
 * @param size Number of bytes.
 * @param out_written Receives the number of bytes written (may be NULL).
 */
bruce_result_t uart__write(bruce_uart_id_t uart, const void *data, size_t size, size_t *out_written);

/**
 * @brief Reads up to `size` bytes, waiting at most `timeout_ms`. Atomic against
 * other handles. Returns BRUCE_OK with *out_read == 0 on timeout.
 *
 * @param uart Handle from uart__open().
 * @param data Buffer for the bytes read.
 * @param size Buffer capacity.
 * @param timeout_ms Maximum wait in milliseconds.
 * @param out_read Receives the number of bytes read.
 */
bruce_result_t
uart__read(bruce_uart_id_t uart, void *data, size_t size, uint32_t timeout_ms, size_t *out_read);

/** @brief Discards any buffered received bytes. */
bruce_result_t uart__flush(bruce_uart_id_t uart);

/** @brief Changes the baud rate (8N1). */
bruce_result_t uart__set_baud(bruce_uart_id_t uart, uint32_t baud);

/**
 * @brief Holds the line for a multi-step transaction: other handles' reads and
 * writes block until uart__release(). Re-entrant for the holding handle. Waits
 * at most `timeout_ms` to acquire.
 */
bruce_result_t uart__acquire(bruce_uart_id_t uart, uint32_t timeout_ms);

/** @brief Ends a transaction started with uart__acquire(). */
bruce_result_t uart__release(bruce_uart_id_t uart);

/**
 * @brief Closes a UART handle. The underlying controller is released once its
 * last handle closes.
 */
bruce_result_t uart__close(bruce_uart_id_t uart);
