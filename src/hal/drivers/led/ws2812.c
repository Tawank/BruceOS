#include "ws2812.h"

#include <stdlib.h>
#include <string.h>

#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "soc/soc_caps.h"

#include "hal/hal_gpio.h"
#include "hal/hal_led_strip.h"
#include "hal/hal_rmt.h"

/* 0.1 us ticks: a 0 bit is 0.3 us high, 0.9 us low; a 1 bit 0.9 us high,
 * 0.3 us low. The line rests low between frames, far past the 280 us reset. */
#define WS2812_RESOLUTION_HZ 10000000
#define WS2812_SHORT 3
#define WS2812_LONG 9
#define WS2812_TIMEOUT_MS 100

typedef struct {
    rmt_channel_handle_t channel;
    rmt_encoder_handle_t encoder;
    uint8_t *frame; /* Green, red, blue per LED, as sent. */
} ws2812_t;

static bool ws2812__send(const ws2812_t *strip, size_t bytes) {
    const rmt_transmit_config_t transmit = {.loop_count = 0};
    return rmt_transmit(strip->channel, strip->encoder, strip->frame, bytes, &transmit) == ESP_OK &&
           rmt_tx_wait_all_done(strip->channel, WS2812_TIMEOUT_MS) == ESP_OK;
}

static void ws2812__free(ws2812_t *strip) {
    if (strip->encoder != NULL) (void)rmt_del_encoder(strip->encoder);
    if (strip->channel != NULL) (void)rmt_del_channel(strip->channel);
    free(strip->frame);
    free(strip);
}

/* Dark until shown. */
static bruce_result_t ws2812__probe(const hal_device_t *device) {
    const ws2812_config_t *config = device->config;
    int gpio = hal_pin_soc_gpio(hal_device_pin(device, "data"));
    if (config == NULL || config->count == 0 || gpio < 0) return BRUCE_ERR_INVALID_ARGUMENT;
    ws2812_t *strip = calloc(1, sizeof(*strip));
    if (strip == NULL) return BRUCE_ERR_NO_MEMORY;
    strip->frame = calloc(config->count, 3);
    if (strip->frame == NULL) {
        free(strip);
        return BRUCE_ERR_NO_MEMORY;
    }
    const rmt_tx_channel_config_t channel = {
        .gpio_num = (gpio_num_t)gpio,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = WS2812_RESOLUTION_HZ,
        .mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL,
        .trans_queue_depth = 1,
    };
    const rmt_bytes_encoder_config_t bytes = {
        .bit0 = {.level0 = 1, .duration0 = WS2812_SHORT, .level1 = 0, .duration1 = WS2812_LONG },
        .bit1 = {.level0 = 1, .duration0 = WS2812_LONG,  .level1 = 0, .duration1 = WS2812_SHORT},
        .flags.msb_first = 1,
    };
    if (hal_rmt_new_tx_channel(&channel, &strip->channel) != ESP_OK ||
        rmt_new_bytes_encoder(&bytes, &strip->encoder) != ESP_OK || rmt_enable(strip->channel) != ESP_OK ||
        !ws2812__send(strip, (size_t)config->count * 3)) {
        ws2812__free(strip);
        return BRUCE_ERR_IO;
    }
    device->state->data = strip;
    return BRUCE_OK;
}

static size_t ws2812__count(const hal_device_t *device) {
    const ws2812_config_t *config = device->config;
    return config->count;
}

static bruce_result_t ws2812__show(const hal_device_t *device, const uint8_t *rgb, size_t count) {
    const ws2812_config_t *config = device->config;
    ws2812_t *strip = device->state->data;
    if (count > config->count) count = config->count;
    memset(strip->frame, 0, (size_t)config->count * 3);
    for (size_t i = 0; i < count; ++i) {
        strip->frame[i * 3] = rgb[i * 3 + 1];
        strip->frame[i * 3 + 1] = rgb[i * 3];
        strip->frame[i * 3 + 2] = rgb[i * 3 + 2];
    }
    return ws2812__send(strip, (size_t)config->count * 3) ? BRUCE_OK : BRUCE_ERR_IO;
}

static const hal_led_strip_api_t ws2812__api = {.count = ws2812__count, .show = ws2812__show};

const hal_driver_t ws2812_driver = {
    .name = "ws2812",
    .class_id = HAL_CLASS_LED_STRIP,
    .probe = ws2812__probe,
    .api = &ws2812__api,
};
