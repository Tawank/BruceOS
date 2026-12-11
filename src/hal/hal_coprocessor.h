#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hal.h"

/* A coprocessor's own ROM loader, to flash it from here: the driver lets go
 * of the chip (its users hold it with hal_device_get()/put() as usual) and
 * hands its SDIO slot to whoever flashes it, as esp-serial-flasher's SDIO
 * port needs it.
 *
 * Between loader_begin() and loader_end(), and only while the device has
 * no users: hal_device_get() fails with BRUCE_ERR_BUSY meanwhile.
 * The board's optional "boot" pin (active: download mode) is the
 * coprocessor's boot strap; without one, reset(download) only resets it
 * and someone must hold its BOOT button. */
typedef struct {
    bruce_result_t (*loader_begin)(const hal_device_t *device);
    void (*loader_end)(const hal_device_t *device);
    bruce_result_t (*reset)(const hal_device_t *device, bool download);
    bruce_result_t (*sdio_card_init)(const hal_device_t *device);
    bruce_result_t (*sdio_read)(const hal_device_t *device, uint8_t function, uint32_t address, void *data,
                                size_t size);
    bruce_result_t (*sdio_write)(const hal_device_t *device, uint8_t function, uint32_t address,
                                 const void *data, size_t size);
} hal_coprocessor_api_t;

bruce_result_t hal_coprocessor_loader_begin(const hal_device_t *device);
void hal_coprocessor_loader_end(const hal_device_t *device);
bruce_result_t hal_coprocessor_reset(const hal_device_t *device, bool download);
/* Whether reset(download) selects download mode by itself. */
bool hal_coprocessor_has_boot_pin(const hal_device_t *device);
bruce_result_t hal_coprocessor_sdio_card_init(const hal_device_t *device);
bruce_result_t hal_coprocessor_sdio_read(const hal_device_t *device, uint8_t function, uint32_t address,
                                         void *data, size_t size);
bruce_result_t hal_coprocessor_sdio_write(const hal_device_t *device, uint8_t function, uint32_t address,
                                          const void *data, size_t size);
