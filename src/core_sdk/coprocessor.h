#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

/**
 * @brief The board's Wi-Fi/Bluetooth coprocessor's ROM loader, to flash it.
 *
 * On a board whose radio is a coprocessor (an ESP32-C6 on an ESP32-P4's
 * SDIO bus, reached through ESP-Hosted), these hand its SDIO slot and reset
 * line to the calling process, as a flasher such as esp-serial-flasher's
 * SDIO port needs them. Wi-Fi and Bluetooth can't start meanwhile.
 */

/**
 * @brief Takes the coprocessor for its ROM loader.
 *
 * Sets up the SDIO slot the coprocessor is on and holds it until
 * coprocessor__release() or the calling process ends. Fails with
 * BRUCE_ERR_BUSY while Wi-Fi or Bluetooth use the coprocessor or another
 * process holds it, BRUCE_ERR_NOT_FOUND on a board without one and
 * BRUCE_ERR_UNSUPPORTED when it isn't on SDIO.
 *
 * @permission coprocessor
 */
bruce_result_t coprocessor__claim(void);

/**
 * @brief Lets the coprocessor go, held in reset until its next user.
 *
 * @permission coprocessor
 */
bruce_result_t coprocessor__release(void);

/**
 * @brief Whether coprocessor__reset(true) selects download mode by itself.
 *
 * False when the board wires the coprocessor's boot strap only to a
 * button: then that button must be held through coprocessor__reset(true).
 */
bool coprocessor__has_boot_pin(void);

/**
 * @brief Resets the coprocessor, into its ROM loader if `download`.
 *
 * Holds its enable line low 100 ms; with a boot pin, that pin selects
 * download mode across the reset.
 *
 * @param download Whether to select download mode.
 * @permission coprocessor
 */
bruce_result_t coprocessor__reset(bool download);

/**
 * @brief Initializes the SDIO card (the coprocessor's ROM loader).
 *
 * After coprocessor__reset(true); BRUCE_ERR_TIMEOUT when nothing answers.
 *
 * @permission coprocessor
 */
bruce_result_t coprocessor__sdio_init(void);

/**
 * @brief Reads from an SDIO function's register space (CMD52/CMD53).
 *
 * @param function SDIO function number.
 * @param address Register address in that function.
 * @param data Receives `size` bytes.
 * @param size Bytes to read.
 * @permission coprocessor
 */
bruce_result_t coprocessor__sdio_read(uint8_t function, uint32_t address, void *data, size_t size);

/**
 * @brief Writes to an SDIO function's register space (CMD52/CMD53).
 *
 * @param function SDIO function number.
 * @param address Register address in that function.
 * @param data Bytes to write.
 * @param size Bytes to write.
 * @permission coprocessor
 */
bruce_result_t coprocessor__sdio_write(uint8_t function, uint32_t address, const void *data, size_t size);
