#include "core_sdk/nrf24.h"

#include "core_sdk/permission.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hal/hal_gpio.h"
#include "hal/hal_nrf24.h"
#include "hal/hal_spi.h"

static StaticSemaphore_t s_nrf24_mutex_storage;
static SemaphoreHandle_t s_nrf24_mutex;
static portMUX_TYPE s_nrf24_init_mux = portMUX_INITIALIZER_UNLOCKED;

/* board.c's "nrf24", for one caller at a time. */
static const hal_device_t *nrf24__device(void) { return hal_device_find("nrf24"); }

static bool nrf24__lock(void) {
    if (s_nrf24_mutex == NULL) {
        portENTER_CRITICAL(&s_nrf24_init_mux);
        if (s_nrf24_mutex == NULL) s_nrf24_mutex = xSemaphoreCreateMutexStatic(&s_nrf24_mutex_storage);
        portEXIT_CRITICAL(&s_nrf24_init_mux);
    }
    return xSemaphoreTake(s_nrf24_mutex, pdMS_TO_TICKS(1000)) == pdTRUE;
}

static void nrf24__unlock(void) { xSemaphoreGive(s_nrf24_mutex); }

void nrf24__get_pins(bruce_nrf24_pins_t *out_pins) {
    if (out_pins == NULL) return;
    const hal_device_t *radio = nrf24__device();
    const hal_spi_master_config_t *bus = hal_spi_bus_config(radio);
    *out_pins = (bruce_nrf24_pins_t){
        .sck = bus != NULL ? bus->sck : -1,
        .miso = bus != NULL ? bus->miso : -1,
        .mosi = bus != NULL ? bus->mosi : -1,
        .cs = hal_pin_soc_gpio(hal_device_pin(radio, "cs")),
        .ce = hal_pin_soc_gpio(hal_device_pin(radio, "ce")),
    };
}

bruce_result_t nrf24__probe(bool *out_connected) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_RF);
    if (permission != BRUCE_OK) return permission;
    if (out_connected == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    *out_connected = false;
    if (!nrf24__lock()) return BRUCE_ERR_BUSY;
    bruce_result_t result = hal_nrf24_check(nrf24__device());
    nrf24__unlock();
    *out_connected = result == BRUCE_OK;
    return result == BRUCE_ERR_NOT_FOUND ? BRUCE_OK : result;
}

bruce_result_t nrf24__set_channel(uint8_t channel) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_RF);
    if (permission != BRUCE_OK) return permission;
    if (channel > BRUCE_NRF24_CHANNEL_MAX) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!nrf24__lock()) return BRUCE_ERR_BUSY;
    bruce_result_t result = hal_nrf24_set_channel(nrf24__device(), channel);
    nrf24__unlock();
    return result;
}

bruce_result_t nrf24__get_channel(uint8_t *out_channel) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_RF);
    if (permission != BRUCE_OK) return permission;
    if (out_channel == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!nrf24__lock()) return BRUCE_ERR_BUSY;
    bruce_result_t result = hal_nrf24_get_channel(nrf24__device(), out_channel);
    nrf24__unlock();
    return result;
}

bruce_result_t
nrf24__scan(uint8_t first_channel, size_t channel_count, uint8_t samples, uint8_t *out_activity) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_RF);
    if (permission != BRUCE_OK) return permission;
    if (channel_count == 0 || out_activity == NULL || samples == 0 ||
        first_channel > BRUCE_NRF24_CHANNEL_MAX ||
        channel_count > (size_t)BRUCE_NRF24_CHANNEL_MAX + 1u - first_channel) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (!nrf24__lock()) return BRUCE_ERR_BUSY;
    bruce_result_t result =
        hal_nrf24_scan(nrf24__device(), first_channel, channel_count, samples, out_activity);
    nrf24__unlock();
    return result;
}
