#include "hal_i2c.h"

#include "driver/gpio.h"
#include "esp_rom_sys.h"

bruce_result_t hal_i2c_open(const hal_device_t *device, uint32_t speed_hz, i2c_master_dev_handle_t *out) {
    const hal_device_t *bus = device != NULL ? device->bus : NULL;
    if (!hal_device_ready(bus) || bus->driver != &hal_i2c_master_driver) return BRUCE_ERR_NOT_FOUND;
    const hal_i2c_api_t *api = bus->driver->api;
    return api->add_device(bus, device->address, speed_hz, out);
}

i2c_master_bus_handle_t hal_i2c_bus(const hal_device_t *bus) {
    if (!hal_device_ready(bus) || bus->driver != &hal_i2c_master_driver) return NULL;
    return bus->state->data;
}

/* ---- Software (bit-bang) bus, open-drain on SDA/SCL ---------------------- */

static void hal_soft_i2c__delay(const hal_i2c_session_t *s) { esp_rom_delay_us(s->half_period_us); }
static void hal_soft_i2c__sda(const hal_i2c_session_t *s, int level) {
    gpio_set_level((gpio_num_t)s->sda, level);
}
static void hal_soft_i2c__scl(const hal_i2c_session_t *s, int level) {
    gpio_set_level((gpio_num_t)s->scl, level);
    if (level) /* Allow a slave to stretch the clock by holding SCL low. */
        for (int i = 0; i < 1000 && gpio_get_level((gpio_num_t)s->scl) == 0; ++i) esp_rom_delay_us(1);
}

static void hal_soft_i2c__start(const hal_i2c_session_t *s) {
    hal_soft_i2c__sda(s, 1);
    hal_soft_i2c__scl(s, 1);
    hal_soft_i2c__delay(s);
    hal_soft_i2c__sda(s, 0);
    hal_soft_i2c__delay(s);
    hal_soft_i2c__scl(s, 0);
    hal_soft_i2c__delay(s);
}

static void hal_soft_i2c__stop(const hal_i2c_session_t *s) {
    hal_soft_i2c__sda(s, 0);
    hal_soft_i2c__delay(s);
    hal_soft_i2c__scl(s, 1);
    hal_soft_i2c__delay(s);
    hal_soft_i2c__sda(s, 1);
    hal_soft_i2c__delay(s);
}

/* Clock out one bit; SCL low between bits. */
static void hal_soft_i2c__write_bit(const hal_i2c_session_t *s, int bit) {
    hal_soft_i2c__sda(s, bit);
    hal_soft_i2c__delay(s);
    hal_soft_i2c__scl(s, 1);
    hal_soft_i2c__delay(s);
    hal_soft_i2c__scl(s, 0);
}

static int hal_soft_i2c__read_bit(const hal_i2c_session_t *s) {
    hal_soft_i2c__sda(s, 1); /* release so the slave can drive. */
    hal_soft_i2c__delay(s);
    hal_soft_i2c__scl(s, 1);
    int bit = gpio_get_level((gpio_num_t)s->sda);
    hal_soft_i2c__delay(s);
    hal_soft_i2c__scl(s, 0);
    return bit;
}

/* Returns true when the slave ACKed (pulled SDA low on the 9th clock). */
static bool hal_soft_i2c__write_byte(const hal_i2c_session_t *s, uint8_t value) {
    for (int i = 7; i >= 0; --i) hal_soft_i2c__write_bit(s, (value >> i) & 1);
    return hal_soft_i2c__read_bit(s) == 0;
}

static uint8_t hal_soft_i2c__read_byte(const hal_i2c_session_t *s, bool ack) {
    uint8_t value = 0;
    for (int i = 0; i < 8; ++i) value = (uint8_t)(value << 1) | (uint8_t)hal_soft_i2c__read_bit(s);
    hal_soft_i2c__write_bit(s, ack ? 0 : 1); /* ACK = 0 to continue, NACK = 1 to end. */
    return value;
}

static bruce_result_t hal_soft_i2c__xfer(const hal_i2c_session_t *s, const uint8_t *write,
                                         size_t write_length, uint8_t *read, size_t read_length) {
    hal_soft_i2c__start(s);
    bool ok = true;
    if (write_length > 0 || read_length == 0) {
        ok = hal_soft_i2c__write_byte(s, (uint8_t)(s->address << 1)); /* address + W */
        for (size_t i = 0; ok && i < write_length; ++i) ok = hal_soft_i2c__write_byte(s, write[i]);
    }
    if (ok && read_length > 0) {
        hal_soft_i2c__start(s); /* repeated start */
        ok = hal_soft_i2c__write_byte(s, (uint8_t)((s->address << 1) | 1)); /* address + R */
        for (size_t i = 0; ok && i < read_length; ++i)
            read[i] = hal_soft_i2c__read_byte(s, i + 1 < read_length);
    }
    hal_soft_i2c__stop(s);
    return ok ? BRUCE_OK : BRUCE_ERR_NOT_FOUND;
}

/* ---- Session dispatch ---------------------------------------------------- */

bruce_result_t hal_i2c_session_open(const hal_device_t *device, uint32_t speed_hz, hal_i2c_session_t *out) {
    const hal_device_t *bus = device != NULL ? device->bus : NULL;
    if (!hal_device_ready(bus) || out == NULL) return BRUCE_ERR_NOT_FOUND;
    if (bus->driver == &hal_i2c_master_driver) {
        const hal_i2c_api_t *api = bus->driver->api;
        out->soft = false;
        return api->add_device(bus, device->address, speed_hz, &out->hw);
    }
    if (bus->driver == &hal_soft_i2c_driver) {
        const hal_i2c_master_config_t *config = bus->config;
        uint32_t speed = speed_hz != 0 ? speed_hz : (config->speed_hz ? config->speed_hz : 100000u);
        *out = (hal_i2c_session_t){
            .soft = true,
            .sda = config->sda,
            .scl = config->scl,
            .address = device->address,
            .half_period_us = 1000000u / (2u * speed) > 0 ? 1000000u / (2u * speed) : 1u,
        };
        return BRUCE_OK;
    }
    return BRUCE_ERR_NOT_FOUND;
}

bruce_result_t hal_i2c_session_transmit(const hal_i2c_session_t *session, const uint8_t *data,
                                        size_t length, uint32_t timeout_ms) {
    if (session == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!session->soft)
        return i2c_master_transmit(session->hw, data, length, (int)timeout_ms) == ESP_OK ? BRUCE_OK
                                                                                         : BRUCE_ERR_IO;
    return hal_soft_i2c__xfer(session, data, length, NULL, 0);
}

bruce_result_t hal_i2c_session_transmit_receive(const hal_i2c_session_t *session, const uint8_t *write,
                                                size_t write_length, uint8_t *read, size_t read_length,
                                                uint32_t timeout_ms) {
    if (session == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!session->soft)
        return i2c_master_transmit_receive(session->hw, write, write_length, read, read_length,
                                           (int)timeout_ms) == ESP_OK
                   ? BRUCE_OK
                   : BRUCE_ERR_IO;
    return hal_soft_i2c__xfer(session, write, write_length, read, read_length);
}

bruce_result_t hal_i2c_session_probe(const hal_i2c_session_t *session, uint32_t timeout_ms) {
    if (session == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (session->soft) return hal_soft_i2c__xfer(session, NULL, 0, NULL, 0);
    return BRUCE_ERR_UNSUPPORTED; /* hardware probes at the bus (hal_i2c_bus_probe). */
}

void hal_i2c_session_close(const hal_i2c_session_t *session) {
    if (session != NULL && !session->soft && session->hw != NULL) (void)i2c_master_bus_rm_device(session->hw);
}

bruce_result_t hal_i2c_bus_probe(const hal_device_t *bus, uint16_t address, uint32_t timeout_ms) {
    if (!hal_device_ready(bus)) return BRUCE_ERR_NOT_FOUND;
    if (bus->driver == &hal_i2c_master_driver) {
        esp_err_t error = i2c_master_probe(bus->state->data, address, (int)timeout_ms);
        if (error == ESP_ERR_NOT_FOUND) return BRUCE_ERR_NOT_FOUND;
        return error == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
    }
    if (bus->driver == &hal_soft_i2c_driver) {
        const hal_i2c_master_config_t *config = bus->config;
        uint32_t speed = config->speed_hz ? config->speed_hz : 100000u;
        hal_i2c_session_t session = {
            .soft = true, .sda = config->sda, .scl = config->scl, .address = address,
            .half_period_us = 1000000u / (2u * speed) > 0 ? 1000000u / (2u * speed) : 1u,
        };
        return hal_soft_i2c__xfer(&session, NULL, 0, NULL, 0);
    }
    return BRUCE_ERR_NOT_FOUND;
}

/* ---- Hardware controller driver ------------------------------------------ */

static bruce_result_t hal_i2c_master__probe(const hal_device_t *device) {
    const hal_i2c_master_config_t *config = device->config;
    if (config == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    i2c_master_bus_config_t bus_config = {
        .i2c_port = config->port,
        .sda_io_num = (gpio_num_t)config->sda,
        .scl_io_num = (gpio_num_t)config->scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = config->pullup,
    };
    i2c_master_bus_handle_t handle = NULL;
    if (i2c_new_master_bus(&bus_config, &handle) != ESP_OK) return BRUCE_ERR_IO;
    device->state->data = handle;
    return BRUCE_OK;
}

static bruce_result_t hal_i2c_master__add_device(const hal_device_t *bus, uint16_t address, uint32_t speed_hz,
                                                 i2c_master_dev_handle_t *out) {
    i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = speed_hz,
    };
    return i2c_master_bus_add_device(bus->state->data, &config, out) == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
}

static const hal_i2c_api_t hal_i2c_master__api = {.add_device = hal_i2c_master__add_device};

const hal_driver_t hal_i2c_master_driver = {
    .name = "i2c-master",
    .class_id = HAL_CLASS_I2C,
    .probe = hal_i2c_master__probe,
    .api = &hal_i2c_master__api,
};

/* ---- Software (bit-bang) bus driver -------------------------------------- */

static bruce_result_t hal_soft_i2c__probe(const hal_device_t *device) {
    const hal_i2c_master_config_t *config = device->config;
    if (config == NULL || config->sda < 0 || config->scl < 0) return BRUCE_ERR_INVALID_ARGUMENT;
    gpio_config_t io = {
        .pin_bit_mask = (UINT64_C(1) << config->sda) | (UINT64_C(1) << config->scl),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD, /* open-drain: drive low, release high. */
        .pull_up_en = config->pullup ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&io) != ESP_OK) return BRUCE_ERR_IO;
    (void)gpio_set_level((gpio_num_t)config->sda, 1); /* idle high (released). */
    (void)gpio_set_level((gpio_num_t)config->scl, 1);
    return BRUCE_OK;
}

const hal_driver_t hal_soft_i2c_driver = {
    .name = "i2c-soft",
    .class_id = HAL_CLASS_I2C,
    .probe = hal_soft_i2c__probe,
};
