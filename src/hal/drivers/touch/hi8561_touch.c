#include "hi8561_touch.h"

#include <stdio.h>
#include <stdlib.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/task.h"
#include "hal/hal_gpio.h"
#include "hal/hal_i2c.h"

#define TAG "hi8561_touch"

/* Timing and memory layout from LilyGO's cpp_bus_driver Hi8561Touch. */
#define HI8561_SPEED_HZ 400000
#define HI8561_TIMEOUT_MS 50
#define HI8561_RESET_MS 10
#define HI8561_BOOT_MS 100
#define HI8561_RETRY_MS 1000
#define HI8561_READY_TRIES 25
#define HI8561_READY_WAIT_MS 2

/* ERAM holds the firmware's section tables: a ready marker and the DSRAM
 * section count, the DSRAM table (25 entries of address and length), then
 * the ESRAM count and table. ESRAM section 1 is the coordinate report. */
#define HI8561_ERAM 0x20011000u
#define HI8561_ERAM_SIZE 0x1000u
#define HI8561_READY 0xA55A
#define HI8561_DSRAM_MAX 25
#define HI8561_ESRAM_MAX 10
#define HI8561_ESRAM_COUNT (HI8561_ERAM + 4 + HI8561_DSRAM_MAX * 8)
#define HI8561_ESRAM_TABLE (HI8561_ESRAM_COUNT + 4)
#define HI8561_DSRAM_HOST_SECTION 3
#define HI8561_COORDINATE_SECTION 1

/* The report: contact count, sequence, gesture, then per contact its
 * big-endian x and y and a pressure byte. Both 0xFFFF: an edge contact. */
#define HI8561_REPORT_SIZE 8
#define HI8561_MAX_CONTACTS 10

typedef struct {
    i2c_master_dev_handle_t i2c;
    TickType_t retry_at;
    bool reset_done;
    uint32_t report_address; /* 0 until found. */
} hi8561_touch_t;

/* The "backdoor" read of chip memory. */
static bool hi8561__read_eram(hi8561_touch_t *chip, uint32_t address, uint8_t *data, size_t size) {
    if (address < HI8561_ERAM || address + size > HI8561_ERAM + HI8561_ERAM_SIZE) return false;
    const uint8_t command[] = {0xF3, (uint8_t)(address >> 24), (uint8_t)(address >> 16), (uint8_t)(address >> 8),
                               (uint8_t)address, 0x03};
    return i2c_master_transmit_receive(chip->i2c, command, sizeof(command), data, size, HI8561_TIMEOUT_MS) == ESP_OK;
}

static uint16_t hi8561__le16(const uint8_t *data) { return (uint16_t)(data[0] | data[1] << 8); }

static uint32_t hi8561__le32(const uint8_t *data) {
    return (uint32_t)data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

static bool hi8561__discover(hi8561_touch_t *chip) {
    uint8_t data[8];
    bool ready = false;
    for (int i = 0; i < HI8561_READY_TRIES && !ready; ++i) {
        if (!hi8561__read_eram(chip, HI8561_ERAM, data, 2)) return false;
        ready = hi8561__le16(data) == HI8561_READY;
        /* At least one tick: pdMS_TO_TICKS(2) is 0 at 100 Hz. */
        if (!ready) vTaskDelay(pdMS_TO_TICKS(HI8561_READY_WAIT_MS) + 1);
    }
    if (!ready) return false;
    if (!hi8561__read_eram(chip, HI8561_ERAM + 2, data, 2)) return false;
    uint16_t dsram_count = hi8561__le16(data);
    if (!hi8561__read_eram(chip, HI8561_ESRAM_COUNT, data, 2)) return false;
    uint16_t esram_count = hi8561__le16(data);
    if (dsram_count <= HI8561_DSRAM_HOST_SECTION || dsram_count > HI8561_DSRAM_MAX ||
        esram_count <= HI8561_COORDINATE_SECTION || esram_count > HI8561_ESRAM_MAX) {
        ESP_LOGW(TAG, "unexpected section counts %u/%u", dsram_count, esram_count);
        return false;
    }
    if (!hi8561__read_eram(chip, HI8561_ESRAM_TABLE + HI8561_COORDINATE_SECTION * 8, data, 8)) return false;
    uint32_t address = hi8561__le32(data);
    uint32_t length = hi8561__le32(&data[4]);
    if (length < HI8561_REPORT_SIZE || address < HI8561_ERAM ||
        address + HI8561_REPORT_SIZE > HI8561_ERAM + HI8561_ERAM_SIZE) {
        return false;
    }
    chip->report_address = address;
    ESP_LOGI(TAG, "reports at 0x%08lx", (unsigned long)address);
    return true;
}

static bruce_result_t hi8561_touch__probe(const hal_device_t *device) {
    hi8561_touch_t *chip = calloc(1, sizeof(*chip));
    if (chip == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = hal_i2c_open(device, HI8561_SPEED_HZ, &chip->i2c);
    if (result != BRUCE_OK) {
        free(chip);
        return result;
    }
    device->state->data = chip;
    return BRUCE_OK;
}

static bruce_result_t hi8561_touch__read(const hal_device_t *device, hal_touch_report_t *out) {
    hi8561_touch_t *chip = device->state->data;
    if (chip->report_address == 0) {
        TickType_t now = xTaskGetTickCount();
        if (chip->reset_done && (int32_t)(now - chip->retry_at) < 0) return BRUCE_OK;
        if (!chip->reset_done) {
            const hal_pin_t *reset = hal_device_pin(device, "reset");
            if (reset != NULL) {
                (void)hal_pin_set(reset, true);
                vTaskDelay(pdMS_TO_TICKS(HI8561_RESET_MS));
                (void)hal_pin_set(reset, false);
                vTaskDelay(pdMS_TO_TICKS(HI8561_BOOT_MS));
            }
            chip->reset_done = true;
        }
        chip->retry_at = xTaskGetTickCount() + pdMS_TO_TICKS(HI8561_RETRY_MS);
        if (!hi8561__discover(chip)) return BRUCE_ERR_NOT_FOUND;
    }
    uint8_t report[HI8561_REPORT_SIZE];
    if (!hi8561__read_eram(chip, chip->report_address, report, sizeof(report))) return BRUCE_ERR_IO;
    if (report[0] == 0 || report[0] > HI8561_MAX_CONTACTS) return BRUCE_OK;
    int32_t x = report[3] << 8 | report[4];
    int32_t y = report[5] << 8 | report[6];
    if (x == 0xFFFF && y == 0xFFFF) return BRUCE_OK;
    const hi8561_touch_config_t *config = device->config;
    hal_touch_orient(config != NULL ? &config->orientation : NULL, &x, &y);
    out->pressed = true;
    out->x = x;
    out->y = y;
    return BRUCE_OK;
}

static void hi8561_touch__describe(const hal_device_t *device, char *out, size_t size) {
    const hi8561_touch_t *chip = device->state->data;
    if (chip->report_address == 0) snprintf(out, size, "not set up yet");
    else snprintf(out, size, "reports at 0x%08lx", (unsigned long)chip->report_address);
}

static const hal_touch_api_t hi8561_touch__api = {.read = hi8561_touch__read};

const hal_driver_t hi8561_touch_driver = {
    .name = "hi8561-touch",
    .class_id = HAL_CLASS_TOUCH,
    .probe = hi8561_touch__probe,
    .describe = hi8561_touch__describe,
    .api = &hi8561_touch__api,
};
