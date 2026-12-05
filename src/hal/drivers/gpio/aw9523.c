#include "aw9523.h"

#include <stdio.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/semphr.h"
#include "hal/hal_gpio.h"
#include "hal/hal_i2c.h"

/* Per port (+1 for port 1): inputs, output levels, direction (0 = output). */
#define AW9523_INPUT 0x00
#define AW9523_OUTPUT 0x02
#define AW9523_CONFIG 0x04
#define AW9523_SPEED_HZ 400000
#define AW9523_TIMEOUT_MS 100

typedef struct {
    i2c_master_dev_handle_t i2c;
    SemaphoreHandle_t lock; /* Read-modify-write of the shared registers. */
} aw9523_t;

static bool aw9523__read(aw9523_t *chip, uint8_t reg, uint8_t *value) {
    return i2c_master_transmit_receive(chip->i2c, &reg, 1, value, 1, AW9523_TIMEOUT_MS) == ESP_OK;
}

static bool aw9523__write(aw9523_t *chip, uint8_t reg, uint8_t value) {
    uint8_t data[] = {reg, value};
    return i2c_master_transmit(chip->i2c, data, sizeof(data), AW9523_TIMEOUT_MS) == ESP_OK;
}

/* Sets the bits of `mask` in register `reg` to those of `bits`. */
static bool aw9523__update(aw9523_t *chip, uint8_t reg, uint8_t mask, uint8_t bits) {
    if (mask == 0) return true;
    uint8_t value = 0;
    if (!aw9523__read(chip, reg, &value)) return false;
    return aw9523__write(chip, reg, (uint8_t)((value & ~mask) | (bits & mask)));
}

static bruce_result_t aw9523__probe(const hal_device_t *device) {
    const aw9523_config_t *config = device->config;
    aw9523_t *chip = calloc(1, sizeof(*chip));
    if (chip == NULL) return BRUCE_ERR_NO_MEMORY;
    chip->lock = xSemaphoreCreateMutex();
    bruce_result_t result =
        chip->lock != NULL ? hal_i2c_open(device, AW9523_SPEED_HZ, &chip->i2c) : BRUCE_ERR_NO_MEMORY;
    uint8_t id = 0;
    /* Register 0x10 reads 0x23 on every AW9523B. */
    if (result == BRUCE_OK && (!aw9523__read(chip, 0x10, &id) || id != 0x23)) result = BRUCE_ERR_NOT_FOUND;
    for (int port = 0; result == BRUCE_OK && config != NULL && port < 2; ++port) {
        uint8_t mask = (uint8_t)(config->mask >> (port * 8));
        /* Levels first, so an output never shows a stale one. */
        if (!aw9523__update(chip, AW9523_OUTPUT + port, mask, (uint8_t)(config->levels >> (port * 8))) ||
            !aw9523__update(chip, AW9523_CONFIG + port, mask, (uint8_t)~(config->outputs >> (port * 8)))) {
            result = BRUCE_ERR_IO;
        }
    }
    if (result != BRUCE_OK) {
        if (chip->i2c != NULL) i2c_master_bus_rm_device(chip->i2c);
        if (chip->lock != NULL) vSemaphoreDelete(chip->lock);
        free(chip);
        return result;
    }
    device->state->data = chip;
    return BRUCE_OK;
}

static bruce_result_t aw9523__set_output(const hal_device_t *device, uint8_t number, bool high) {
    aw9523_t *chip = device->state->data;
    if (number > 15) return BRUCE_ERR_INVALID_ARGUMENT;
    uint8_t port = number / 8, bit = (uint8_t)(1u << (number % 8));
    xSemaphoreTake(chip->lock, portMAX_DELAY);
    bool ok = aw9523__update(chip, AW9523_OUTPUT + port, bit, high ? bit : 0) &&
              aw9523__update(chip, AW9523_CONFIG + port, bit, 0);
    xSemaphoreGive(chip->lock);
    return ok ? BRUCE_OK : BRUCE_ERR_IO;
}

static bruce_result_t aw9523__get(const hal_device_t *device, uint8_t number, bool *high) {
    aw9523_t *chip = device->state->data;
    if (number > 15) return BRUCE_ERR_INVALID_ARGUMENT;
    uint8_t value = 0;
    if (!aw9523__read(chip, (uint8_t)(AW9523_INPUT + number / 8), &value)) return BRUCE_ERR_IO;
    *high = (value >> (number % 8)) & 1u;
    return BRUCE_OK;
}

static const hal_gpio_api_t aw9523__api = {.set_output = aw9523__set_output, .get = aw9523__get};

const hal_driver_t aw9523_driver = {
    .name = "aw9523",
    .class_id = HAL_CLASS_GPIO,
    .probe = aw9523__probe,
    .api = &aw9523__api,
};
