#include "gt9895.h"

#include <stdio.h>
#include <stdlib.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/task.h"
#include "hal/hal_gpio.h"
#include "hal/hal_i2c.h"

#define TAG "gt9895"

/* Timing and layout from LilyGO's cpp_bus_driver Gt9895. */
#define GT9895_SPEED_HZ 400000
#define GT9895_TIMEOUT_MS 50
#define GT9895_RESET_MS 30
#define GT9895_BOOT_MS 100
#define GT9895_RETRY_MS 1000

#define GT9895_FIRMWARE_INFO 0x00010014u
#define GT9895_FIRMWARE_INFO_SIZE 28
#define GT9895_RUNTIME_INFO 0x00010070u
#define GT9895_RUNTIME_INFO_MAX 1024
/* Runtime info: length, version (16), features (10), fixed parameters (4),
 * five arrays of 16-bit values each led by its count, then the misc block
 * (at least 48 bytes) with the command and touch report addresses. */
#define GT9895_RUNTIME_ARRAYS_AT (2 + 16 + 10 + 4)
#define GT9895_RUNTIME_ARRAY_COUNT 5
#define GT9895_RUNTIME_MISC_SIZE 48
#define GT9895_MISC_TOUCH_ADDRESS 44

/* A report: an 8-byte event header and 8 bytes per contact, each block
 * followed by its 16-bit checksum. */
#define GT9895_HEADER_SIZE 8
#define GT9895_CONTACT_SIZE 8
#define GT9895_REPORT_SIZE (GT9895_HEADER_SIZE + GT9895_CONTACT_SIZE + 2)
#define GT9895_EVENT_TOUCH 0x80

typedef struct {
    i2c_master_dev_handle_t i2c;
    TickType_t ready_at; /* Out of reset and booted. */
    TickType_t retry_at;
    uint32_t touch_address; /* 0 until found. */
    char product[9];
    bool pressed;
    int32_t x, y;
} gt9895_t;

static bool gt9895__read(gt9895_t *chip, uint32_t address, uint8_t *data, size_t size) {
    const uint8_t command[] = {(uint8_t)(address >> 24), (uint8_t)(address >> 16), (uint8_t)(address >> 8),
                               (uint8_t)address};
    return i2c_master_transmit_receive(chip->i2c, command, sizeof(command), data, size, GT9895_TIMEOUT_MS) == ESP_OK;
}

static uint16_t gt9895__le16(const uint8_t *data) { return (uint16_t)(data[0] | data[1] << 8); }

static uint32_t gt9895__le32(const uint8_t *data) {
    return (uint32_t)data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

/* The last two bytes are the 16-bit sum of the ones before. */
static bool gt9895__checksum_ok(const uint8_t *data, size_t size) {
    uint16_t sum = 0;
    for (size_t i = 0; i + 2 < size; ++i) sum = (uint16_t)(sum + data[i]);
    return sum == gt9895__le16(&data[size - 2]);
}

/* Checks the firmware is a GT9895's and finds where it puts touch reports. */
static bool gt9895__discover(gt9895_t *chip) {
    uint8_t info[GT9895_FIRMWARE_INFO_SIZE];
    if (!gt9895__read(chip, GT9895_FIRMWARE_INFO, info, sizeof(info)) || !gt9895__checksum_ok(info, sizeof(info))) {
        return false;
    }
    /* Bytes 10-17: the patch's product ID, "9895..." */
    snprintf(chip->product, sizeof(chip->product), "%.8s", (const char *)&info[10]);
    if (info[10] != '9' || info[11] != '8' || info[12] != '9' || info[13] != '5') {
        ESP_LOGW(TAG, "not a GT9895 (product %s)", chip->product);
        return false;
    }

    uint8_t length_bytes[2];
    if (!gt9895__read(chip, GT9895_RUNTIME_INFO, length_bytes, sizeof(length_bytes))) return false;
    size_t length = gt9895__le16(length_bytes);
    size_t minimum = GT9895_RUNTIME_ARRAYS_AT + GT9895_RUNTIME_ARRAY_COUNT + GT9895_RUNTIME_MISC_SIZE + 2;
    if (length < minimum || length > GT9895_RUNTIME_INFO_MAX) return false;
    uint8_t *runtime = malloc(length);
    if (runtime == NULL) return false;
    bool ok = gt9895__read(chip, GT9895_RUNTIME_INFO, runtime, length) && gt9895__checksum_ok(runtime, length);
    size_t offset = GT9895_RUNTIME_ARRAYS_AT;
    for (int i = 0; ok && i < GT9895_RUNTIME_ARRAY_COUNT; ++i) {
        ok = offset < length - 2;
        if (ok) offset += 1 + (size_t)runtime[offset] * 2;
    }
    ok = ok && offset + GT9895_RUNTIME_MISC_SIZE <= length - 2;
    if (ok) chip->touch_address = gt9895__le32(&runtime[offset + GT9895_MISC_TOUCH_ADDRESS]);
    free(runtime);
    if (ok && chip->touch_address != 0) ESP_LOGI(TAG, "%s, reports at 0x%08lx", chip->product, (unsigned long)chip->touch_address);
    return ok && chip->touch_address != 0;
}

/* Acknowledges the report, so the next one sets the event byte again. */
static void gt9895__clear(gt9895_t *chip) {
    uint32_t address = chip->touch_address;
    const uint8_t packet[] = {(uint8_t)(address >> 24), (uint8_t)(address >> 16), (uint8_t)(address >> 8),
                              (uint8_t)address, 0};
    (void)i2c_master_transmit(chip->i2c, packet, sizeof(packet), GT9895_TIMEOUT_MS);
}

/* Pulses reset; the chip is set up on the first read, once it has booted. */
static bruce_result_t gt9895__probe(const hal_device_t *device) {
    gt9895_t *chip = calloc(1, sizeof(*chip));
    if (chip == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = hal_i2c_open(device, GT9895_SPEED_HZ, &chip->i2c);
    if (result != BRUCE_OK) {
        free(chip);
        return result;
    }
    const hal_pin_t *reset = hal_device_pin(device, "reset");
    if (reset != NULL) {
        (void)hal_pin_set(reset, true);
        vTaskDelay(pdMS_TO_TICKS(GT9895_RESET_MS));
        (void)hal_pin_set(reset, false);
    }
    chip->ready_at = chip->retry_at = xTaskGetTickCount() + pdMS_TO_TICKS(GT9895_BOOT_MS);
    device->state->data = chip;
    return BRUCE_OK;
}

static void gt9895__report(const hal_device_t *device, const gt9895_t *chip, hal_touch_report_t *out) {
    if (!chip->pressed) return;
    const gt9895_config_t *config = device->config;
    int32_t x = chip->x, y = chip->y;
    if (config != NULL && config->raw_width > 0 && config->raw_height > 0) {
        x = x * config->width / config->raw_width;
        y = y * config->height / config->raw_height;
        if (x >= config->width) x = config->width - 1;
        if (y >= config->height) y = config->height - 1;
    }
    hal_touch_orient(config != NULL ? &config->orientation : NULL, &x, &y);
    if (config != NULL && config->margin > 0) {
        bool swapped = config->orientation.swap_xy;
        int32_t screen_w = (swapped ? config->height : config->width) - 2 * config->margin;
        int32_t screen_h = (swapped ? config->width : config->height) - 2 * config->margin;
        x -= config->margin;
        y -= config->margin;
        x = x < 0 ? 0 : x >= screen_w ? screen_w - 1 : x;
        y = y < 0 ? 0 : y >= screen_h ? screen_h - 1 : y;
    }
    out->pressed = true;
    out->x = x;
    out->y = y;
}

static bruce_result_t gt9895__read_touch(const hal_device_t *device, hal_touch_report_t *out) {
    gt9895_t *chip = device->state->data;
    if (chip->touch_address == 0) {
        TickType_t now = xTaskGetTickCount();
        if ((int32_t)(now - chip->retry_at) < 0) return BRUCE_OK;
        chip->retry_at = now + pdMS_TO_TICKS(GT9895_RETRY_MS);
        if (!gt9895__discover(chip)) return BRUCE_ERR_NOT_FOUND;
    }
    uint8_t report[GT9895_REPORT_SIZE];
    if (!gt9895__read(chip, chip->touch_address, report, sizeof(report))) {
        gt9895__report(device, chip, out);
        return BRUCE_ERR_IO;
    }
    /* No event since the last one: the finger is where it was. */
    if (report[0] != 0 && gt9895__checksum_ok(report, GT9895_HEADER_SIZE)) {
        if (report[0] & GT9895_EVENT_TOUCH) {
            int contacts = report[2] & 0x0F;
            const uint8_t *contact = &report[GT9895_HEADER_SIZE];
            if (contacts == 0) {
                chip->pressed = false;
            } else if (contacts > 1 || gt9895__checksum_ok(contact, GT9895_CONTACT_SIZE + 2)) {
                /* Only the first contact is read; with more, its checksum covers them all. */
                chip->pressed = true;
                chip->x = gt9895__le16(&contact[2]);
                chip->y = gt9895__le16(&contact[4]);
            }
        }
        gt9895__clear(chip);
    }
    gt9895__report(device, chip, out);
    return BRUCE_OK;
}

static void gt9895__describe(const hal_device_t *device, char *out, size_t size) {
    const gt9895_t *chip = device->state->data;
    if (chip->touch_address == 0) snprintf(out, size, "not set up yet");
    else snprintf(out, size, "product %s, reports at 0x%08lx", chip->product, (unsigned long)chip->touch_address);
}

static const hal_touch_api_t gt9895__api = {.read = gt9895__read_touch};

const hal_driver_t gt9895_driver = {
    .name = "gt9895",
    .class_id = HAL_CLASS_TOUCH,
    .probe = gt9895__probe,
    .describe = gt9895__describe,
    .api = &gt9895__api,
};
