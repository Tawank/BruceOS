#include "hal_spi.h"

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"

bruce_result_t hal_spi_open(const hal_device_t *device, const spi_device_interface_config_t *config,
                            spi_device_handle_t *out) {
    const hal_device_t *bus = device != NULL ? device->bus : NULL;
    if (!hal_device_ready(bus) || bus->driver != &hal_spi_master_driver) return BRUCE_ERR_NOT_FOUND;
    const hal_spi_api_t *api = bus->driver->api;
    return api->add_device(bus, config, out);
}

const hal_spi_master_config_t *hal_spi_bus_config(const hal_device_t *device) {
    const hal_device_t *bus = device != NULL ? device->bus : NULL;
    if (bus == NULL) return NULL;
    bool spi = bus->driver == &hal_spi_master_driver || bus->driver == &hal_soft_spi_driver;
    return spi ? bus->config : NULL;
}

bruce_result_t hal_spi_session_open(const hal_device_t *device,
                                    const spi_device_interface_config_t *config, hal_spi_session_t *out) {
    const hal_device_t *bus = device != NULL ? device->bus : NULL;
    if (!hal_device_ready(bus) || config == NULL || out == NULL) return BRUCE_ERR_NOT_FOUND;
    if (bus->driver == &hal_spi_master_driver) {
        const hal_spi_api_t *api = bus->driver->api;
        out->soft = false;
        return api->add_device(bus, config, &out->hw);
    }
    if (bus->driver == &hal_soft_spi_driver) {
        const hal_spi_master_config_t *bus_config = bus->config;
        out->soft = true;
        out->hw = NULL;
        out->sck = bus_config->sck;
        out->mosi = bus_config->mosi;
        out->miso = bus_config->miso;
        out->cs = config->spics_io_num;
        out->mode = (uint8_t)config->mode;
        /* A hardware host would own the chip select; here the session drives it,
         * so set it up as an output, idle (deasserted) high. Drivers that keep
         * CS themselves pass -1 and configure their own pin. */
        if (out->cs >= 0) {
            (void)gpio_set_level((gpio_num_t)out->cs, 1);
            if (gpio_set_direction((gpio_num_t)out->cs, GPIO_MODE_OUTPUT) != ESP_OK) return BRUCE_ERR_IO;
            (void)gpio_set_level((gpio_num_t)out->cs, 1);
        }
        return BRUCE_OK;
    }
    return BRUCE_ERR_NOT_FOUND;
}

/* One full-duplex byte, MSB first, obeying the session's SPI mode. */
static uint8_t hal_soft_spi__byte(const hal_spi_session_t *session, uint8_t out) {
    int cpol = (session->mode >> 1) & 1;
    int cpha = session->mode & 1;
    uint8_t in = 0;
    for (int bit = 7; bit >= 0; --bit) {
        int level = (out >> bit) & 1;
        if (cpha == 0) {
            if (session->mosi >= 0) gpio_set_level((gpio_num_t)session->mosi, level);
            gpio_set_level((gpio_num_t)session->sck, !cpol); /* Leading edge: sample. */
            in = (uint8_t)(in << 1) | (session->miso >= 0 ? gpio_get_level((gpio_num_t)session->miso) : 0);
            gpio_set_level((gpio_num_t)session->sck, cpol); /* Trailing edge. */
        } else {
            gpio_set_level((gpio_num_t)session->sck, !cpol); /* Leading edge: set up. */
            if (session->mosi >= 0) gpio_set_level((gpio_num_t)session->mosi, level);
            gpio_set_level((gpio_num_t)session->sck, cpol); /* Trailing edge: sample. */
            in = (uint8_t)(in << 1) | (session->miso >= 0 ? gpio_get_level((gpio_num_t)session->miso) : 0);
        }
    }
    return in;
}

bruce_result_t hal_spi_session_transfer(const hal_spi_session_t *session, const void *tx, void *rx,
                                        size_t len) {
    if (session == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!session->soft) {
        spi_transaction_t transaction = {.length = len * 8, .tx_buffer = tx, .rx_buffer = rx};
        return spi_device_polling_transmit(session->hw, &transaction) == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
    }
    const uint8_t *write = tx;
    uint8_t *read = rx;
    if (session->cs >= 0) gpio_set_level((gpio_num_t)session->cs, 0);
    for (size_t i = 0; i < len; ++i) {
        uint8_t in = hal_soft_spi__byte(session, write != NULL ? write[i] : 0);
        if (read != NULL) read[i] = in;
    }
    if (session->cs >= 0) gpio_set_level((gpio_num_t)session->cs, 1);
    return BRUCE_OK;
}

bruce_result_t hal_spi_session_acquire(const hal_spi_session_t *session) {
    if (session == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (session->soft) return BRUCE_OK;
    return spi_device_acquire_bus(session->hw, portMAX_DELAY) == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
}

void hal_spi_session_release(const hal_spi_session_t *session) {
    if (session != NULL && !session->soft) spi_device_release_bus(session->hw);
}

void hal_spi_session_close(const hal_spi_session_t *session) {
    if (session != NULL && !session->soft && session->hw != NULL) (void)spi_bus_remove_device(session->hw);
}

static bruce_result_t hal_spi_master__probe(const hal_device_t *device) {
    const hal_spi_master_config_t *config = device->config;
    if (config == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    spi_bus_config_t bus = {
        .sclk_io_num = config->sck,
        .mosi_io_num = config->mosi,
        .miso_io_num = config->miso,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = config->max_transfer,
    };
    return spi_bus_initialize((spi_host_device_t)config->host, &bus, SPI_DMA_CH_AUTO) == ESP_OK ? BRUCE_OK
                                                                                               : BRUCE_ERR_IO;
}

static bruce_result_t hal_spi_master__add_device(const hal_device_t *bus, const spi_device_interface_config_t *config,
                                                 spi_device_handle_t *out) {
    const hal_spi_master_config_t *bus_config = bus->config;
    esp_err_t error = spi_bus_add_device((spi_host_device_t)bus_config->host, config, out);
    return error == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
}

static const hal_spi_api_t hal_spi_master__api = {.add_device = hal_spi_master__add_device};

const hal_driver_t hal_spi_master_driver = {
    .name = "spi-master",
    .class_id = HAL_CLASS_SPI,
    .probe = hal_spi_master__probe,
    .api = &hal_spi_master__api,
};

/* The bit-banged bus only sets its pins' directions; transfers run in the
 * session, which the chip driver owns. SCK idles low, matching mode 0. */
static bruce_result_t hal_soft_spi__probe(const hal_device_t *device) {
    const hal_spi_master_config_t *config = device->config;
    if (config == NULL || config->sck < 0 || config->mosi < 0) return BRUCE_ERR_INVALID_ARGUMENT;
    if (gpio_set_direction((gpio_num_t)config->sck, GPIO_MODE_OUTPUT) != ESP_OK) return BRUCE_ERR_IO;
    if (gpio_set_direction((gpio_num_t)config->mosi, GPIO_MODE_OUTPUT) != ESP_OK) return BRUCE_ERR_IO;
    (void)gpio_set_level((gpio_num_t)config->sck, 0);
    (void)gpio_set_level((gpio_num_t)config->mosi, 0);
    if (config->miso >= 0) {
        if (gpio_set_direction((gpio_num_t)config->miso, GPIO_MODE_INPUT) != ESP_OK) return BRUCE_ERR_IO;
        (void)gpio_set_pull_mode((gpio_num_t)config->miso, GPIO_FLOATING);
    }
    return BRUCE_OK;
}

const hal_driver_t hal_soft_spi_driver = {
    .name = "spi-soft",
    .class_id = HAL_CLASS_SPI,
    .probe = hal_soft_spi__probe,
};
