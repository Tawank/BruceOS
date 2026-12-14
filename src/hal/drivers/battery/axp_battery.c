#include "axp_battery.h"

#include <stdlib.h>

#include "hal/hal_battery.h"
#include "hal/hal_i2c.h"

/* M5Unified's AXP2101_Class.cpp and AXP192_Class.cpp. */
#define AXP2101_ADC_ENABLE 0x30
#define AXP2101_ADC_ENABLE_MASK 0x0F
#define AXP2101_BATTERY_PERCENT 0xA4
#define AXP192_ADC_ENABLE 0x82
#define AXP192_ADC_ENABLE_ALL 0xFF
#define AXP192_BATTERY_VOLTAGE 0x78 /* 12 bits, 1.1 mV each. */
/* Status register 0x00, bit 5: VBUS good (XPowersLib isVbusGood(), isVbusIn()). */
#define AXP_STATUS 0x00
#define AXP_VBUS 0x20
#define AXP_SPEED_HZ 400000
#define AXP_TIMEOUT_MS 100

typedef struct {
    i2c_master_dev_handle_t i2c;
    bool configured;
} axp_battery_t;

/* The chip isn't touched here: one that doesn't answer yet is read again later. */
static bruce_result_t axp_battery__probe(const hal_device_t *device) {
    axp_battery_t *chip = calloc(1, sizeof(*chip));
    if (chip == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = hal_i2c_open(device, AXP_SPEED_HZ, &chip->i2c);
    if (result != BRUCE_OK) {
        free(chip);
        return result;
    }
    device->state->data = chip;
    return BRUCE_OK;
}

static bool axp_battery__read_reg(axp_battery_t *chip, uint8_t reg, uint8_t *out, size_t size) {
    return i2c_master_transmit_receive(chip->i2c, &reg, 1, out, size, AXP_TIMEOUT_MS) == ESP_OK;
}

static bool axp_battery__enable_adc(axp_battery_t *chip, uint8_t reg, uint8_t value) {
    if (chip->configured) return true;
    uint8_t data[] = {reg, value};
    chip->configured = i2c_master_transmit(chip->i2c, data, sizeof(data), AXP_TIMEOUT_MS) == ESP_OK;
    return chip->configured;
}

static bruce_result_t axp_battery__status(axp_battery_t *chip, hal_battery_reading_t *out) {
    uint8_t status = 0;
    if (!axp_battery__read_reg(chip, AXP_STATUS, &status, 1)) return BRUCE_ERR_IO;
    out->charging = (status & AXP_VBUS) != 0;
    return BRUCE_OK;
}

static bruce_result_t axp2101_battery__read(const hal_device_t *device, hal_battery_reading_t *out) {
    axp_battery_t *chip = device->state->data;
    uint8_t raw = 0;
    if (!axp_battery__enable_adc(chip, AXP2101_ADC_ENABLE, AXP2101_ADC_ENABLE_MASK) ||
        !axp_battery__read_reg(chip, AXP2101_BATTERY_PERCENT, &raw, 1)) {
        return BRUCE_ERR_IO;
    }
    int percent = (int8_t)raw; /* Negative without a battery. */
    out->percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    return axp_battery__status(chip, out);
}

static bruce_result_t axp192_battery__read(const hal_device_t *device, hal_battery_reading_t *out) {
    axp_battery_t *chip = device->state->data;
    uint8_t raw[2] = {0};
    if (!axp_battery__enable_adc(chip, AXP192_ADC_ENABLE, AXP192_ADC_ENABLE_ALL) ||
        !axp_battery__read_reg(chip, AXP192_BATTERY_VOLTAGE, raw, sizeof(raw))) {
        return BRUCE_ERR_IO;
    }
    int adc12 = ((int)raw[0] << 4) | (raw[1] & 0x0F);
    out->percent = hal_battery_percent_from_mv(adc12 * 11 / 10);
    return axp_battery__status(chip, out);
}

static const hal_battery_api_t axp2101_battery__api = {.read = axp2101_battery__read};
static const hal_battery_api_t axp192_battery__api = {.read = axp192_battery__read};

const hal_driver_t axp2101_battery_driver = {
    .name = "axp2101-battery",
    .class_id = HAL_CLASS_BATTERY,
    .probe = axp_battery__probe,
    .api = &axp2101_battery__api,
};

const hal_driver_t axp192_battery_driver = {
    .name = "axp192-battery",
    .class_id = HAL_CLASS_BATTERY,
    .probe = axp_battery__probe,
    .api = &axp192_battery__api,
};
