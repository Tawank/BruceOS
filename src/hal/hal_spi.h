#pragma once

#include "driver/spi_master.h" // IWYU pragma: keep
#include "hal.h"

/* Operations of a HAL_CLASS_SPI bus driver. */
typedef struct {
    bruce_result_t (*add_device)(const hal_device_t *bus, const spi_device_interface_config_t *config,
                                 spi_device_handle_t *out);
} hal_spi_api_t;

/* A handle for `device` on its parent SPI bus. `config` gives the clock,
 * mode and chip select. The bus must be a hardware host; for a bus that may
 * be bit-banged (see hal_soft_spi_driver) open a session instead. */
bruce_result_t hal_spi_open(const hal_device_t *device, const spi_device_interface_config_t *config,
                            spi_device_handle_t *out);

/* A device opened on either a hardware host or a software (bit-banged) bus.
 * The same code path serves both: a radio driver opens a session, transfers
 * on it, and (when it holds the bus across several transfers) acquires and
 * releases it, without caring which kind of bus carries it. */
typedef struct {
    bool soft;              /* true: bit-banged on sck/mosi/miso below. */
    spi_device_handle_t hw; /* Hardware host device; unused when soft. */
    int sck;                /* Software bus pins, copied from its config. */
    int mosi;
    int miso;
    int cs;        /* config->spics_io_num: -1 when the driver drives CS itself. */
    uint8_t mode;  /* SPI mode 0..3 (CPOL<<1 | CPHA). */
} hal_spi_session_t;

/* Open `device` on its parent bus, hardware or software. `config` gives the
 * clock, mode and chip select, exactly as for hal_spi_open. */
bruce_result_t hal_spi_session_open(const hal_device_t *device,
                                    const spi_device_interface_config_t *config, hal_spi_session_t *out);

/* Full-duplex transfer of `len` bytes. `tx` may be NULL (sends zeros), `rx`
 * may be NULL (discards). When the session owns the chip select (cs >= 0) it
 * is asserted around the transfer; otherwise the caller drives it. */
bruce_result_t hal_spi_session_transfer(const hal_spi_session_t *session, const void *tx, void *rx,
                                        size_t len);

/* Hold / release the bus across several transfers. Acquiring a software bus
 * always succeeds: it has no other master to arbitrate against. */
bruce_result_t hal_spi_session_acquire(const hal_spi_session_t *session);
void hal_spi_session_release(const hal_spi_session_t *session);

/* Release a session opened with hal_spi_session_open. Removes the chip from a
 * hardware host; nothing to undo on a software bus. */
void hal_spi_session_close(const hal_spi_session_t *session);

/* One of the ESP32's SPI hosts, with DMA. Drivers outside the HAL that
 * share the host (SD card, display) find it already set up and only add
 * their chip to it. */
typedef struct {
    uint8_t host; /* SPI2_HOST, SPI3_HOST... */
    int8_t sck;
    int8_t mosi;
    int8_t miso; /* -1: none. */
    uint32_t max_transfer; /* Bytes in one transaction (an LCD sends a whole frame in one). */
} hal_spi_master_config_t;

extern const hal_driver_t hal_spi_master_driver;

#define HAL_SPI_MASTER(id, ...)                                                                   \
    static const hal_spi_master_config_t id##__spi = {__VA_ARGS__};                               \
    HAL_DEVICE(id, .driver = &hal_spi_master_driver, .config = &id##__spi)

/* A bit-banged SPI bus on arbitrary GPIOs. It takes the same config struct as
 * the hardware master (its `host` is ignored) and is a HAL_CLASS_SPI bus like
 * one, so a device picks it the same way. Slow (hundreds of kHz) and CPU-bound:
 * for control-rate chips (CC1101, NRF24) on a board whose two hardware hosts
 * are already taken, not for displays or SD cards. */
extern const hal_driver_t hal_soft_spi_driver;

#define HAL_SOFT_SPI(id, ...)                                                                     \
    static const hal_spi_master_config_t id##__spi = {__VA_ARGS__};                               \
    HAL_DEVICE(id, .driver = &hal_soft_spi_driver, .config = &id##__spi)

/* The settings of `device`'s parent SPI bus (host and pins), for code that
 * still sets up its own chip on it; NULL when the parent isn't one. */
const hal_spi_master_config_t *hal_spi_bus_config(const hal_device_t *device);
