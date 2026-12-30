#pragma once

#include "driver/i2c_master.h" // IWYU pragma: keep
#include "hal.h"

/* Operations of a HAL_CLASS_I2C bus driver. */
typedef struct {
    bruce_result_t (*add_device)(const hal_device_t *bus, uint16_t address, uint32_t speed_hz,
                                 i2c_master_dev_handle_t *out);
} hal_i2c_api_t;

/* A handle for `device` on its parent I2C bus, at its address. The bus must be a
 * hardware controller; for a bus that may be bit-banged (see hal_soft_i2c_driver)
 * open a session instead. */
bruce_result_t hal_i2c_open(const hal_device_t *device, uint32_t speed_hz, i2c_master_dev_handle_t *out);

/* A device opened on either a hardware controller or a software (bit-banged) bus.
 * The same code path serves both: a chip driver opens a session, transmits and
 * transmit-receives on it, without caring which kind of bus carries it. */
typedef struct {
    bool soft;                   /* true: bit-banged on sda/scl below. */
    i2c_master_dev_handle_t hw;  /* Hardware controller device; unused when soft. */
    int sda;                     /* Software bus pins, copied from its config. */
    int scl;
    uint16_t address;            /* 7-bit device address. */
    uint32_t half_period_us;     /* Software clock half-period. */
} hal_i2c_session_t;

/* Open `device` on its parent bus, hardware or software, at `speed_hz`. */
bruce_result_t hal_i2c_session_open(const hal_device_t *device, uint32_t speed_hz, hal_i2c_session_t *out);

/* Write `length` bytes to the device (START, address+W, data, STOP). */
bruce_result_t hal_i2c_session_transmit(const hal_i2c_session_t *session, const uint8_t *data,
                                        size_t length, uint32_t timeout_ms);

/* Write then read (START, addr+W, write; repeated START, addr+R, read; STOP). */
bruce_result_t hal_i2c_session_transmit_receive(const hal_i2c_session_t *session, const uint8_t *write,
                                                size_t write_length, uint8_t *read, size_t read_length,
                                                uint32_t timeout_ms);

/* Address-only probe: true when the device ACKs its address. */
bruce_result_t hal_i2c_session_probe(const hal_i2c_session_t *session, uint32_t timeout_ms);

/* Release a session opened with hal_i2c_session_open. Removes the device from a
 * hardware controller; nothing to undo on a software bus. */
void hal_i2c_session_close(const hal_i2c_session_t *session);

/* Probe `address` on a ready bus (board or extmod), hardware or software. */
bruce_result_t hal_i2c_bus_probe(const hal_device_t *bus, uint16_t address, uint32_t timeout_ms);

/* One of the ESP32's I2C controllers. */
typedef struct {
    int8_t port; /* I2C_NUM_0, I2C_NUM_1... */
    int8_t sda;
    int8_t scl;
    bool pullup; /* The ESP's internal pull-ups, for boards without their own. */
    uint32_t speed_hz; /* For chips whose driver leaves the clock to the board. */
} hal_i2c_master_config_t;

extern const hal_driver_t hal_i2c_master_driver;

#define HAL_I2C_MASTER(id, ...)                                                                   \
    static const hal_i2c_master_config_t id##__i2c = {__VA_ARGS__};                               \
    HAL_DEVICE(id, .driver = &hal_i2c_master_driver, .config = &id##__i2c)

/* The ESP-IDF bus of a ready hal_i2c_master_driver device, else NULL. */
i2c_master_bus_handle_t hal_i2c_bus(const hal_device_t *bus);

/* A bit-banged I2C bus on arbitrary GPIOs. It takes the same config struct as
 * the hardware master (its `port` is ignored) and is a HAL_CLASS_I2C bus like
 * one, so a device picks it the same way. Slow (~100 kHz) and CPU-bound, for
 * control-rate chips (GPIO expanders, sensors) on a board whose hardware I2C
 * controllers are already taken. Needs pull-ups on SDA/SCL (external, or the
 * config's `pullup` enables the ESP's internal ones). */
extern const hal_driver_t hal_soft_i2c_driver;
