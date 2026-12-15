#include "quadrature.h"

#include <stdlib.h>

#include "driver/gpio.h"
#include "hal/hal_gpio.h"

typedef struct {
    gpio_num_t a, b;
    uint8_t state;
    int steps;
} quadrature_t;

/* Steps by (old state << 2 | new state), a state being (A << 1 | B). A
 * transition that skips a state counts as none. */
static const int8_t s_steps[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};

static uint8_t quadrature__state(const quadrature_t *encoder) {
    return (uint8_t)(((gpio_get_level(encoder->a) == 0) << 1) | (gpio_get_level(encoder->b) == 0));
}

static bruce_result_t quadrature__probe(const hal_device_t *device) {
    const quadrature_config_t *config = device->config;
    int a = hal_pin_soc_gpio(hal_device_pin(device, "a"));
    int b = hal_pin_soc_gpio(hal_device_pin(device, "b"));
    if (config == NULL || config->steps_per_detent == 0 || a < 0 || b < 0) return BRUCE_ERR_INVALID_ARGUMENT;
    gpio_config_t inputs = {
        .pin_bit_mask = 1ULL << a | 1ULL << b, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE
    };
    if (gpio_config(&inputs) != ESP_OK) return BRUCE_ERR_INVALID_ARGUMENT;
    quadrature_t *encoder = calloc(1, sizeof(*encoder));
    if (encoder == NULL) return BRUCE_ERR_NO_MEMORY;
    encoder->a = (gpio_num_t)a;
    encoder->b = (gpio_num_t)b;
    encoder->state = quadrature__state(encoder);
    device->state->data = encoder;
    return BRUCE_OK;
}

static int quadrature__read(const hal_device_t *device) {
    const quadrature_config_t *config = device->config;
    quadrature_t *encoder = device->state->data;
    uint8_t state = quadrature__state(encoder);
    encoder->steps += s_steps[(encoder->state << 2) | state];
    encoder->state = state;
    int detents = encoder->steps / config->steps_per_detent;
    encoder->steps -= detents * config->steps_per_detent;
    return detents;
}

static uint16_t quadrature__detents_per_turn(const hal_device_t *device) {
    const quadrature_config_t *config = device->config;
    return config->detents_per_turn;
}

static const hal_encoder_api_t quadrature__api = {
    .read = quadrature__read, .detents_per_turn = quadrature__detents_per_turn
};

const hal_driver_t quadrature_driver = {
    .name = "quadrature",
    .class_id = HAL_CLASS_ENCODER,
    .probe = quadrature__probe,
    .api = &quadrature__api,
};
