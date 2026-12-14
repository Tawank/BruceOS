#pragma once

#include "driver/uart.h" // IWYU pragma: keep
#include "hal.h"

/* The settings of a device on one of the ESP32's UARTs that has no driver
 * yet (`gps`, `modem`): its .config, with SoC pins "rx" and "tx" named from
 * the ESP's side. */
typedef struct {
    uint8_t port;
    uint32_t baud;      /* At start. */
    uint32_t fast_baud; /* The fastest to switch to; 0 keeps `baud`. */
} hal_uart_config_t;

/* Installs the UART driver on the device's port, 8N1, with a receive buffer only. */
bool hal_uart_open(const hal_device_t *device, int rx_buffer);
