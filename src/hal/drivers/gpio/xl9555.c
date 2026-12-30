#include "xl9555.h"

#include <stdio.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "hal/hal_gpio.h"
#include "hal/hal_i2c.h"

/* Registers 0x00/0x01 read the inputs, 0x02/0x03 are the output ports,
 * 0x06/0x07 the direction (0 = output). */
#define XL9555_INPUT 0x00
#define XL9555_OUTPUT 0x02
#define XL9555_DIRECTION 0x06
#define XL9555_SPEED_HZ 400000
#define XL9555_TIMEOUT_MS 100

typedef struct {
    hal_i2c_session_t i2c;
    uint16_t levels;
    bool kept; /* Set up before an ESP reset: its outputs were left as they were. */
    uint16_t inputs;
    bool dynamic_outputs;
    SemaphoreHandle_t lock;
    StaticSemaphore_t lock_storage;
} xl9555_t;

static bool xl9555__write(xl9555_t *chip, uint8_t reg, uint16_t value) {
    uint8_t data[] = {reg, (uint8_t)value, (uint8_t)(value >> 8)};
    return hal_i2c_session_transmit(&chip->i2c, data, sizeof(data), XL9555_TIMEOUT_MS) == BRUCE_OK;
}

static bool xl9555__read(xl9555_t *chip, uint8_t reg, uint16_t *value) {
    uint8_t data[2];
    if (hal_i2c_session_transmit_receive(&chip->i2c, &reg, 1, data, sizeof(data), XL9555_TIMEOUT_MS) !=
        BRUCE_OK)
        return false;
    *value = (uint16_t)(data[1] << 8 | data[0]);
    return true;
}

static bruce_result_t xl9555__probe(const hal_device_t *device) {
    const xl9555_config_t *config = device->config;
    xl9555_t *chip = calloc(1, sizeof(*chip));
    if (chip == NULL) return BRUCE_ERR_NO_MEMORY;
    chip->lock = xSemaphoreCreateMutexStatic(&chip->lock_storage);
    chip->levels = config != NULL ? config->levels : 0;
    uint16_t inputs = config != NULL ? config->inputs : 0;
    chip->inputs = inputs;
    chip->dynamic_outputs = config != NULL && config->dynamic_outputs;
    bruce_result_t result = hal_i2c_session_open(device, XL9555_SPEED_HZ, &chip->i2c);
    /* Every pin powers up as an input, so outputs where the board has them
     * mean an earlier boot set it up and only the ESP restarted: keep what it
     * drives (a modem or a sensor's firmware stays up); their drivers reset
     * what they need to. */
    uint16_t direction = 0xFFFF;
    chip->kept = result == BRUCE_OK && inputs != 0xFFFF && xl9555__read(chip, XL9555_DIRECTION, &direction) &&
                 direction == inputs && xl9555__read(chip, XL9555_OUTPUT, &chip->levels);
    bool ok = result == BRUCE_OK;
    if (ok && !chip->kept) {
        ok = xl9555__write(chip, XL9555_OUTPUT, 0) && xl9555__write(chip, XL9555_DIRECTION, inputs);
        if (ok) {
            vTaskDelay(pdMS_TO_TICKS(20));
            ok = xl9555__write(chip, XL9555_OUTPUT, chip->levels);
        }
    }
    if (!ok) {
        hal_i2c_session_close(&chip->i2c);
        vSemaphoreDelete(chip->lock);
        free(chip);
        return result == BRUCE_OK ? BRUCE_ERR_NOT_FOUND : result;
    }
    device->state->data = chip;
    return BRUCE_OK;
}

static bruce_result_t xl9555__set_output(const hal_device_t *device, uint8_t number, bool high) {
    xl9555_t *chip = device->state->data;
    if (number > 15) return BRUCE_ERR_INVALID_ARGUMENT;
    uint16_t bit = (uint16_t)(1u << number);
    xSemaphoreTake(chip->lock, portMAX_DELAY);
    uint16_t levels = high ? (uint16_t)(chip->levels | bit) : (uint16_t)(chip->levels & ~bit);
    bool ok = xl9555__write(chip, XL9555_OUTPUT, levels);
    if (ok) {
        chip->levels = levels;
        if (chip->dynamic_outputs && (chip->inputs & bit) != 0) {
            uint16_t inputs = (uint16_t)(chip->inputs & ~bit);
            ok = xl9555__write(chip, XL9555_DIRECTION, inputs);
            if (ok) chip->inputs = inputs;
        }
    }
    xSemaphoreGive(chip->lock);
    return ok ? BRUCE_OK : BRUCE_ERR_IO;
}

static bruce_result_t xl9555__get(const hal_device_t *device, uint8_t number, bool *high) {
    xl9555_t *chip = device->state->data;
    if (number > 15) return BRUCE_ERR_INVALID_ARGUMENT;
    uint8_t reg = XL9555_INPUT;
    uint8_t value[2];
    if (hal_i2c_session_transmit_receive(&chip->i2c, &reg, 1, value, sizeof(value), XL9555_TIMEOUT_MS) !=
        BRUCE_OK) {
        return BRUCE_ERR_IO;
    }
    *high = (((uint16_t)value[1] << 8 | value[0]) >> number) & 1u;
    return BRUCE_OK;
}

static void xl9555__describe(const hal_device_t *device, char *out, size_t size) {
    const xl9555_t *chip = device->state->data;
    snprintf(out, size, "outputs 0x%04x at probe%s", chip->levels, chip->kept ? ", kept through a restart" : "");
}

static const hal_gpio_api_t xl9555__api = {.set_output = xl9555__set_output, .get = xl9555__get};

const hal_driver_t xl9555_driver = {
    .name = "xl9555",
    .class_id = HAL_CLASS_GPIO,
    .probe = xl9555__probe,
    .describe = xl9555__describe,
    .api = &xl9555__api,
};
