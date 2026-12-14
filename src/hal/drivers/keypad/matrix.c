#include "matrix.h"

#include <stdio.h>
#include <stdlib.h>

#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "hal/hal_gpio.h"

#define MATRIX_OUTPUTS 3
#define MATRIX_ROWS 7
#define MATRIX_COLS (1 << MATRIX_OUTPUTS)
#define MATRIX_SETTLE_US 30

typedef struct {
    gpio_num_t out[MATRIX_OUTPUTS];
    gpio_num_t in[MATRIX_ROWS];
    uint8_t down[MATRIX_COLS];    /* Rows held in each column at the last scan. */
    uint8_t changed[MATRIX_COLS]; /* Not handed out yet. */
    bool scanned;
} matrix_t;

static bool
matrix__pins(const hal_device_t *device, const char *prefix, gpio_num_t *out, int count, uint64_t *mask) {
    for (int i = 0; i < count; ++i) {
        char role[8];
        snprintf(role, sizeof(role), "%s%d", prefix, i);
        int gpio = hal_pin_soc_gpio(hal_device_pin(device, role));
        if (gpio < 0) return false;
        out[i] = (gpio_num_t)gpio;
        *mask |= 1ULL << gpio;
    }
    return true;
}

static void matrix__select(matrix_t *matrix, int line) {
    for (int i = 0; i < MATRIX_OUTPUTS; ++i) (void)gpio_set_level(matrix->out[i], (line >> i) & 1);
}

static bruce_result_t matrix__probe(const hal_device_t *device) {
    matrix_t *matrix = calloc(1, sizeof(*matrix));
    if (matrix == NULL) return BRUCE_ERR_NO_MEMORY;
    gpio_config_t outputs = {.mode = GPIO_MODE_OUTPUT};
    gpio_config_t inputs = {.mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    if (!matrix__pins(device, "out", matrix->out, MATRIX_OUTPUTS, &outputs.pin_bit_mask) ||
        !matrix__pins(device, "in", matrix->in, MATRIX_ROWS, &inputs.pin_bit_mask) ||
        gpio_config(&outputs) != ESP_OK || gpio_config(&inputs) != ESP_OK) {
        free(matrix);
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    matrix__select(matrix, 0);
    device->state->data = matrix;
    return BRUCE_OK;
}

static void matrix__scan(matrix_t *matrix) {
    for (int line = 0; line < MATRIX_COLS; ++line) {
        matrix__select(matrix, line);
        esp_rom_delay_us(MATRIX_SETTLE_US);
        uint8_t rows = 0;
        for (int row = 0; row < MATRIX_ROWS; ++row) {
            if (gpio_get_level(matrix->in[row]) == 0) rows |= (uint8_t)(1u << row);
        }
        int col = MATRIX_COLS - 1 - line;
        matrix->changed[col] = matrix->down[col] ^ rows;
        matrix->down[col] = rows;
    }
    matrix__select(matrix, 0);
}

/* One scan's changes, then BRUCE_ERR_NOT_FOUND; the call after that scans again. */
static bruce_result_t matrix__next_event(const hal_device_t *device, hal_keypad_event_t *out) {
    matrix_t *matrix = device->state->data;
    if (!matrix->scanned) matrix__scan(matrix);
    matrix->scanned = true;
    for (int col = 0; col < MATRIX_COLS; ++col) {
        if (matrix->changed[col] == 0) continue;
        int row = __builtin_ctz(matrix->changed[col]);
        uint8_t bit = (uint8_t)(1u << row);
        matrix->changed[col] &= (uint8_t)~bit;
        *out = (hal_keypad_event_t){.row = row, .col = col, .pressed = (matrix->down[col] & bit) != 0};
        return BRUCE_OK;
    }
    matrix->scanned = false;
    return BRUCE_ERR_NOT_FOUND;
}

static const hal_keypad_api_t matrix__api = {.next_event = matrix__next_event};

const hal_driver_t matrix_keypad_driver = {
    .name = "matrix-keypad",
    .class_id = HAL_CLASS_KEYPAD,
    .probe = matrix__probe,
    .api = &matrix__api,
};
