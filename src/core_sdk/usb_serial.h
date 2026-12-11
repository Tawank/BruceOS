#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

/**
 * @brief USB-to-serial adapters plugged into the USB port in Host mode
 * (core_sdk/usb.h): CDC-ACM devices (Arduino, ESP32-S2/S3/C3 boards,
 * Raspberry Pi Pico), CH340/CH341, CP210x and FTDI chips.
 *
 * One adapter at a time, opened by one app. On targets with USB OTG.
 */

/** @brief Parity for bruce_usb_serial_config_t. */
typedef enum {
    BRUCE_USB_SERIAL_PARITY_NONE = 0,
    BRUCE_USB_SERIAL_PARITY_ODD,
    BRUCE_USB_SERIAL_PARITY_EVEN,
} bruce_usb_serial_parity_t;

/** @brief Line settings. Zero fields take the defaults: 115200 8N1. */
typedef struct {
    uint32_t baud;
    uint8_t data_bits; /**< 5 to 8. */
    bruce_usb_serial_parity_t parity;
    uint8_t stop_bits; /**< 1 or 2. */
} bruce_usb_serial_config_t;

/** @brief Longest usb_serial__name(), with its NUL. */
#define BRUCE_USB_SERIAL_NAME_MAX 24

/** @brief Whether the board can take serial adapters: it supports Host mode. */
bool usb_serial__supported(void);

/**
 * @brief Opens the adapter plugged in and sets its line, DTR and RTS on.
 *
 * @return BRUCE_ERR_UNSUPPORTED without usb_serial__supported();
 *         BRUCE_ERR_INVALID_STATE outside Host mode;
 *         BRUCE_ERR_BUSY while open and not yet usb_serial__close()d (also once unplugged);
 *         BRUCE_ERR_NOT_FOUND when no serial adapter is plugged in.
 */
bruce_result_t usb_serial__open(const bruce_usb_serial_config_t *config);

/** @brief Whether an adapter is open and still plugged in. */
bool usb_serial__is_open(void);

/** @brief The open adapter's kind, e.g. "CH340", "CP210x", "FTDI", "CDC-ACM"; "" when none. */
const char *usb_serial__name(void);

/** @brief Changes the line settings of the open adapter. */
bruce_result_t usb_serial__configure(const bruce_usb_serial_config_t *config);

/** @brief Sets DTR and RTS (an ESP32 or Arduino resets on their edges). */
bruce_result_t usb_serial__set_lines(bool dtr, bool rts);

/**
 * @brief Reads what the adapter received, waiting up to `timeout_ms` for a first byte.
 *
 * @return BRUCE_ERR_TIMEOUT when nothing came; BRUCE_ERR_NOT_FOUND once the
 *         adapter is unplugged (it is closed then); BRUCE_ERR_INVALID_STATE when none is open.
 */
bruce_result_t usb_serial__read(void *buffer, size_t capacity, uint32_t timeout_ms, size_t *out_size);

/** @brief Sends `size` bytes; returns once they are out or after a second. */
bruce_result_t usb_serial__write(const void *data, size_t size);

/** @brief Closes the adapter. No-op when none is open. */
void usb_serial__close(void);
