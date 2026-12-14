#include "ft5x06.h"

#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/task.h"
#include "hal/hal_gpio.h"
#include "hal/hal_i2c.h"

/* FocalTech's register map (as ESP-IDF's esp_lcd_touch_ft5x06 and Linux's
 * edt-ft5x06 use it). Only the first point is read. */
#define FT5X06_TD_STATUS 0x02
#define FT5X06_TOUCH1_XH 0x03
#define FT5X06_SPEED_HZ 400000
#define FT5X06_TIMEOUT_MS 50
#define FT5X06_RESET_MS 10
#define FT5X06_BOOT_MS 150

static bruce_result_t ft5x06__probe(const hal_device_t *device) {
    i2c_master_dev_handle_t i2c = NULL;
    bruce_result_t result = hal_i2c_open(device, FT5X06_SPEED_HZ, &i2c);
    if (result != BRUCE_OK) return result;
    const hal_pin_t *reset = hal_device_pin(device, "reset");
    if (reset != NULL) {
        (void)hal_pin_set(reset, true);
        vTaskDelay(pdMS_TO_TICKS(FT5X06_RESET_MS));
        (void)hal_pin_set(reset, false);
        vTaskDelay(pdMS_TO_TICKS(FT5X06_BOOT_MS));
    }
    device->state->data = i2c;
    return BRUCE_OK;
}

static bool ft5x06__read_reg(i2c_master_dev_handle_t i2c, uint8_t reg, uint8_t *out, size_t size) {
    return i2c_master_transmit_receive(i2c, &reg, 1, out, size, FT5X06_TIMEOUT_MS) == ESP_OK;
}

static bruce_result_t ft5x06__read(const hal_device_t *device, hal_touch_report_t *out) {
    i2c_master_dev_handle_t i2c = device->state->data;
    uint8_t status = 0;
    if (!ft5x06__read_reg(i2c, FT5X06_TD_STATUS, &status, 1)) return BRUCE_ERR_IO;
    if ((status & 0x0F) == 0) return BRUCE_OK;
    uint8_t point[4] = {0};
    if (!ft5x06__read_reg(i2c, FT5X06_TOUCH1_XH, point, sizeof(point))) return BRUCE_ERR_IO;
    out->x = ((int32_t)(point[0] & 0x0F) << 8) | point[1];
    out->y = ((int32_t)(point[2] & 0x0F) << 8) | point[3];
    const ft5x06_config_t *config = device->config;
    hal_touch_orient(config != NULL ? &config->orientation : NULL, &out->x, &out->y);
    out->pressed = true;
    return BRUCE_OK;
}

static const hal_touch_api_t ft5x06__api = {.read = ft5x06__read};

const hal_driver_t ft5x06_driver = {
    .name = "ft5x06",
    .class_id = HAL_CLASS_TOUCH,
    .probe = ft5x06__probe,
    .api = &ft5x06__api,
};
