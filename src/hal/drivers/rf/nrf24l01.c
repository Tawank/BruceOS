#include "nrf24l01.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/task.h"
#include "hal/hal_gpio.h"
#include "hal/hal_nrf24.h"
#include "hal/hal_spi.h"

#define NRF24_SPI_CLOCK_HZ 10000000

#define NRF24_CMD_R_REGISTER 0x00u
#define NRF24_CMD_W_REGISTER 0x20u
#define NRF24_CMD_NOP 0xffu

#define NRF24_REG_CONFIG 0x00u
#define NRF24_REG_EN_AA 0x01u
#define NRF24_REG_EN_RXADDR 0x02u
#define NRF24_REG_SETUP_AW 0x03u
#define NRF24_REG_RF_CH 0x05u
#define NRF24_REG_RF_SETUP 0x06u
#define NRF24_REG_RPD 0x09u
#define NRF24_REG_RX_ADDR_P0 0x0au

#define NRF24_CONFIG_PWR_UP (1u << 1)
#define NRF24_CONFIG_PRIM_RX (1u << 0)

/* state->data points at this session once opened on first use. NRF24 is a
 * single active instance, so one static session serves it. */
static hal_spi_session_t s_session;

static int nrf24l01__ce(const hal_device_t *device) { return hal_pin_soc_gpio(hal_device_pin(device, "ce")); }

static bruce_result_t nrf24l01__probe(const hal_device_t *device) {
    if (hal_pin_soc_gpio(hal_device_pin(device, "cs")) < 0 || nrf24l01__ce(device) < 0)
        return BRUCE_ERR_INVALID_ARGUMENT;
    return BRUCE_OK;
}

static bruce_result_t nrf24l01__open(const hal_device_t *device) {
    if (device->state->data != NULL) return BRUCE_OK;
    /* gpio_config() also takes the pad from a peripheral that had it at reset. */
    const gpio_config_t ce = {.pin_bit_mask = 1ULL << nrf24l01__ce(device), .mode = GPIO_MODE_OUTPUT};
    if (gpio_config(&ce) != ESP_OK || gpio_set_level(nrf24l01__ce(device), 0) != ESP_OK) return BRUCE_ERR_IO;
    const spi_device_interface_config_t config = {
        .clock_speed_hz = NRF24_SPI_CLOCK_HZ,
        .mode = 0,
        .spics_io_num = hal_pin_soc_gpio(hal_device_pin(device, "cs")),
        .queue_size = 1,
    };
    bruce_result_t result = hal_spi_session_open(device, &config, &s_session);
    if (result != BRUCE_OK) return result;
    device->state->data = &s_session;
    vTaskDelay(1); /* At least 5 ms: one tick, since pdMS_TO_TICKS(5) is 0 at 100 Hz. */
    return BRUCE_OK;
}

static bruce_result_t nrf24l01__transfer(
    const hal_device_t *device, uint8_t command, const uint8_t *write_data, uint8_t *read_data, size_t size
) {
    uint8_t tx[6] = {command};
    uint8_t rx[6] = {0};
    if (size >= sizeof(tx)) return BRUCE_ERR_INVALID_ARGUMENT;
    if (write_data != NULL) memcpy(&tx[1], write_data, size);
    else memset(&tx[1], NRF24_CMD_NOP, size);
    if (hal_spi_session_transfer(device->state->data, tx, rx, size + 1u) != BRUCE_OK) return BRUCE_ERR_IO;
    if (read_data != NULL) memcpy(read_data, &rx[1], size);
    return BRUCE_OK;
}

static bruce_result_t nrf24l01__read(const hal_device_t *device, uint8_t reg, uint8_t *value) {
    return nrf24l01__transfer(device, NRF24_CMD_R_REGISTER | reg, NULL, value, 1);
}

static bruce_result_t nrf24l01__write(const hal_device_t *device, uint8_t reg, uint8_t value) {
    return nrf24l01__transfer(device, NRF24_CMD_W_REGISTER | reg, &value, NULL, 1);
}

/* The chip is there when a register takes another value. */
static bruce_result_t nrf24l01__check(const hal_device_t *device) {
    bruce_result_t result = nrf24l01__open(device);
    uint8_t original = 0;
    if (result == BRUCE_OK) result = nrf24l01__read(device, NRF24_REG_SETUP_AW, &original);
    if (result != BRUCE_OK) return result;
    uint8_t test = original == 1u ? 3u : 1u;
    result = nrf24l01__write(device, NRF24_REG_SETUP_AW, test);
    uint8_t readback = 0;
    if (result == BRUCE_OK) result = nrf24l01__read(device, NRF24_REG_SETUP_AW, &readback);
    if (result != BRUCE_OK) return result;
    (void)nrf24l01__write(device, NRF24_REG_SETUP_AW, original);
    return readback == test ? BRUCE_OK : BRUCE_ERR_NOT_FOUND;
}

static bruce_result_t nrf24l01__set_channel(const hal_device_t *device, uint8_t channel) {
    return nrf24l01__write(device, NRF24_REG_RF_CH, channel);
}

static bruce_result_t nrf24l01__get_channel(const hal_device_t *device, uint8_t *out_channel) {
    return nrf24l01__read(device, NRF24_REG_RF_CH, out_channel);
}

static bruce_result_t nrf24l01__scan(
    const hal_device_t *device, uint8_t first_channel, size_t channel_count, uint8_t samples,
    uint8_t *out_activity
) {
    static const uint8_t address[5] = {0x55, 0x2a, 0x55, 0x2a, 0x55};
    const int ce = nrf24l01__ce(device);
    uint8_t channel = 0; /* Set again after the scan. */
    bruce_result_t result = nrf24l01__read(device, NRF24_REG_RF_CH, &channel);
    if (result != BRUCE_OK) return result;
    result = nrf24l01__write(device, NRF24_REG_CONFIG, NRF24_CONFIG_PWR_UP | NRF24_CONFIG_PRIM_RX);
    if (result == BRUCE_OK) result = nrf24l01__write(device, NRF24_REG_EN_AA, 0);
    if (result == BRUCE_OK) result = nrf24l01__write(device, NRF24_REG_EN_RXADDR, 1);
    if (result == BRUCE_OK) result = nrf24l01__write(device, NRF24_REG_RF_SETUP, 0x06);
    if (result == BRUCE_OK)
        result = nrf24l01__transfer(
            device, NRF24_CMD_W_REGISTER | NRF24_REG_RX_ADDR_P0, address, NULL, sizeof(address)
        );
    vTaskDelay(1); /* At least 2 ms: one tick, since pdMS_TO_TICKS(2) is 0 at 100 Hz. */

    memset(out_activity, 0, channel_count);
    for (uint8_t sample = 0; result == BRUCE_OK && sample < samples; ++sample) {
        for (size_t index = 0; result == BRUCE_OK && index < channel_count; ++index) {
            result = nrf24l01__write(device, NRF24_REG_RF_CH, (uint8_t)(first_channel + index));
            if (result != BRUCE_OK) break;
            gpio_set_level(ce, 1);
            esp_rom_delay_us(140);
            uint8_t rpd = 0;
            result = nrf24l01__read(device, NRF24_REG_RPD, &rpd);
            gpio_set_level(ce, 0);
            if (result == BRUCE_OK && (rpd & 1u) != 0) out_activity[index]++;
        }
    }
    (void)nrf24l01__write(device, NRF24_REG_CONFIG, 0);
    bruce_result_t restored = nrf24l01__write(device, NRF24_REG_RF_CH, channel);
    return result != BRUCE_OK ? result : restored;
}

static const hal_nrf24_api_t nrf24l01__api = {
    .check = nrf24l01__check,
    .set_channel = nrf24l01__set_channel,
    .get_channel = nrf24l01__get_channel,
    .scan = nrf24l01__scan,
};

const hal_driver_t nrf24l01_driver = {
    .name = "nrf24l01",
    .class_id = HAL_CLASS_NRF24,
    .probe = nrf24l01__probe,
    .api = &nrf24l01__api,
};
