#include "axp192.h"

#include <stdlib.h>

#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/semphr.h"
#include "hal/hal_gpio.h"
#include "hal/hal_i2c.h"

/* M5Unified's AXP192_Class.cpp: 0x12 switches the supplies on and off,
 * 0x28 holds LDO2's voltage in the upper nibble and LDO3's in the lower,
 * (mV - 1800) / 100 each. */
#define AXP192_POWER_OUTPUT 0x12
#define AXP192_LDO23_VOLTAGE 0x28
#define AXP192_SPEED_HZ 400000
#define AXP192_TIMEOUT_MS 100

typedef struct {
    i2c_master_dev_handle_t i2c;
    SemaphoreHandle_t lock;
} axp192_t;

static bool axp192__read(axp192_t *chip, uint8_t reg, uint8_t *value) {
    return i2c_master_transmit_receive(chip->i2c, &reg, 1, value, 1, AXP192_TIMEOUT_MS) == ESP_OK;
}

static bool axp192__update(axp192_t *chip, uint8_t reg, uint8_t mask, uint8_t bits) {
    uint8_t value = 0;
    if (!axp192__read(chip, reg, &value)) return false;
    uint8_t data[] = {reg, (uint8_t)((value & ~mask) | (bits & mask))};
    return i2c_master_transmit(chip->i2c, data, sizeof(data), AXP192_TIMEOUT_MS) == ESP_OK;
}

static bool axp192__set_ldo(axp192_t *chip, uint16_t mv, bool ldo2) {
    if (mv == 0) return true;
    if (mv < 1800) mv = 1800;
    if (mv > 3300) mv = 3300;
    uint8_t code = (uint8_t)((mv - 1800) / 100);
    return ldo2 ? axp192__update(chip, AXP192_LDO23_VOLTAGE, 0xF0, (uint8_t)(code << 4))
                : axp192__update(chip, AXP192_LDO23_VOLTAGE, 0x0F, code);
}

static bruce_result_t axp192__probe(const hal_device_t *device) {
    const axp192_config_t *config = device->config;
    axp192_t *chip = calloc(1, sizeof(*chip));
    if (chip == NULL) return BRUCE_ERR_NO_MEMORY;
    chip->lock = xSemaphoreCreateMutex();
    bruce_result_t result =
        chip->lock != NULL ? hal_i2c_open(device, AXP192_SPEED_HZ, &chip->i2c) : BRUCE_ERR_NO_MEMORY;
    uint8_t value = 0;
    if (result == BRUCE_OK && !axp192__read(chip, AXP192_POWER_OUTPUT, &value)) result = BRUCE_ERR_NOT_FOUND;
    if (result == BRUCE_OK && config != NULL &&
        (!axp192__set_ldo(chip, config->ldo2_mv, true) || !axp192__set_ldo(chip, config->ldo3_mv, false))) {
        result = BRUCE_ERR_IO;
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

static bruce_result_t axp192__set_output(const hal_device_t *device, uint8_t number, bool high) {
    axp192_t *chip = device->state->data;
    if (number > 7) return BRUCE_ERR_INVALID_ARGUMENT;
    uint8_t bit = (uint8_t)(1u << number);
    xSemaphoreTake(chip->lock, portMAX_DELAY);
    bool ok = axp192__update(chip, AXP192_POWER_OUTPUT, bit, high ? bit : 0);
    xSemaphoreGive(chip->lock);
    return ok ? BRUCE_OK : BRUCE_ERR_IO;
}

static bruce_result_t axp192__get(const hal_device_t *device, uint8_t number, bool *high) {
    axp192_t *chip = device->state->data;
    if (number > 7) return BRUCE_ERR_INVALID_ARGUMENT;
    uint8_t value = 0;
    if (!axp192__read(chip, AXP192_POWER_OUTPUT, &value)) return BRUCE_ERR_IO;
    *high = (value >> number) & 1u;
    return BRUCE_OK;
}

static const hal_gpio_api_t axp192__api = {.set_output = axp192__set_output, .get = axp192__get};

const hal_driver_t axp192_driver = {
    .name = "axp192",
    .class_id = HAL_CLASS_GPIO,
    .probe = axp192__probe,
    .api = &axp192__api,
};
