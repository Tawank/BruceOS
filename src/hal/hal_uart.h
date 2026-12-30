#pragma once

#include "driver/uart.h" // IWYU pragma: keep
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "hal.h"

/* Up to this many software (RMT-backed) UARTs may be open at once. Each uses
 * one RMT TX and one RX channel while open; the chip has only a few, shared
 * with IR and the LED strip, so opening fails gracefully when none are free. */
#define HAL_SOFT_UART_MAX 2

/* A software UART's port is one of these virtual ids, past the real ports, so
 * the one `port` field tells the two kinds apart (see hal_uart_read ...). */
#define HAL_SOFT_UART_BASE UART_NUM_MAX
#define HAL_UART_IS_SOFT(port) ((port) >= HAL_SOFT_UART_BASE)

/* The settings of a device on one of the ESP32's UARTs that has no driver
 * yet (`gps`, `modem`): its .config, with SoC pins "rx" and "tx" named from
 * the ESP's side. */
typedef struct {
    uint8_t port;
    uint32_t baud;      /* At start. */
    uint32_t fast_baud;     /* The fastest to switch to; 0 keeps `baud`. */
    uint32_t fallback_baud; /* Optional alternate rate when a receiver is silent. */
    bool reset_pins_on_close;
    bool software; /* Bit-bang over RMT on "rx"/"tx" instead of a hardware controller. */
} hal_uart_config_t;

/* Installs the UART driver on the device's port, 8N1, with a receive buffer only.
 * A missing "tx" pin leaves TX disconnected. A software port (see .software)
 * takes the two RMT channels instead; `rx_buffer` sizes its receive stream. */
bool hal_uart_open(const hal_device_t *device, int rx_buffer);

/* Closes an open UART and optionally resets the UART GPIO routing. */
void hal_uart_close(const hal_device_t *device);

/* Read/write/control by port, dispatching to the hardware controller or, for
 * a software port, to its RMT bit-bang. A consumer holds the `port` from its
 * device's config and never cares which kind it is. `hal_uart_read` returns
 * the byte count (>= 0) or a negative error, like uart_read_bytes. */
int hal_uart_read(int port, void *buffer, size_t length, TickType_t ticks_to_wait);
int hal_uart_write(int port, const void *data, size_t length);
bool hal_uart_wait_tx_done(int port, TickType_t ticks_to_wait);
bool hal_uart_set_baudrate(int port, uint32_t baud);
void hal_uart_flush_input(int port);
