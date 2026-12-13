#include "hal/drivers/audio/i2s.h"

#include <stdlib.h>

#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "hal/hal_audio.h"
#include "hal/hal_i2c.h"

#define TAG "hal_audio_i2s"
#define I2S_AUDIO_DMA_DESCRIPTORS 6u

typedef struct {
    i2s_chan_handle_t channel;
    hal_audio_render_t render;
    bool running;
} i2s_audio_state_t;

/* Start the ES8311 DAC as a 48 kHz, 16-bit I2S slave after clocks are running. */
static bruce_result_t es8311_enable(const hal_device_t *device, bool has_mclk) {
    const uint8_t configuration[][2] = {
        {0x44, 0x08}, /* I2C noise immunity (written twice, as the datasheet asks). */
        {0x44, 0x08},
        {0x01, 0x30}, {0x02, 0x00}, {0x03, 0x10}, {0x16, 0x24}, {0x04, 0x10}, {0x05, 0x00},
        {0x0B, 0x00}, {0x0C, 0x00}, {0x10, 0x1F}, {0x11, 0x7F}, /* Reference and analog power. */
        {0x00, 0x80}, /* Slave mode, power on. */
        {0x01, has_mclk ? 0x3F : 0xB5}, /* MCLK pin or BCLK. */
        {0x02, has_mclk ? 0x00 : 0x18}, /* Direct MCLK or BCLK x 8. */
        {0x13, 0x10}, /* Route DAC to the output driver. */
        {0x1B, 0x0A}, {0x1C, 0x6A},
        {0x09, 0x0C}, /* DAC input: I2S, 16-bit. */
        {0x0A, 0x0C},
        {0x0E, 0x02}, {0x12, 0x00}, /* Power up DAC. */
        {0x14, 0x1A}, {0x0D, 0x01}, /* Power analog circuitry. */
        {0x15, 0x40}, {0x37, 0x08}, /* Bypass DAC equalizer. */
        {0x45, 0x00},
        {0x32, 0xBF}, /* DAC volume: 0 dB. */
        {0x31, 0x00}, /* Unmute. */
    };
    i2c_master_dev_handle_t dev;
    const hal_i2c_master_config_t *bus = device->bus->config;
    if (hal_i2c_open(device, bus->speed_hz, &dev) != BRUCE_OK) {
        ESP_LOGW(TAG, "es8311: board I2C bus unavailable");
        return BRUCE_ERR_NOT_INITIALIZED;
    }
    uint8_t id_reg = 0xFD;
    uint8_t id[2] = {0};
    esp_err_t error = i2c_master_transmit_receive(dev, &id_reg, 1, id, sizeof(id), 100);
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "es8311: no answer (%s)", esp_err_to_name(error));
    } else {
        ESP_LOGI(TAG, "es8311: chip id %02X%02X", id[0], id[1]);
    }
    for (size_t i = 0; error == ESP_OK && i < sizeof(configuration) / sizeof(configuration[0]); ++i) {
        error = i2c_master_transmit(dev, configuration[i], sizeof(configuration[i]), 100);
        if (error != ESP_OK) ESP_LOGW(TAG, "es8311: write %02X failed (%s)", configuration[i][0], esp_err_to_name(error));
    }
    (void)i2c_master_bus_rm_device(dev);
    return error == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
}

static gpio_num_t audio_pin(const hal_device_t *device, const char *role) {
    const hal_pin_t *pin = hal_device_pin(device, role);
    return pin != NULL && pin->controller == NULL ? (gpio_num_t)pin->number : I2S_GPIO_UNUSED;
}

static bool IRAM_ATTR i2s_audio_sent(i2s_chan_handle_t channel, i2s_event_data_t *event, void *context) {
    (void)channel;
    i2s_audio_state_t *state = context;
    state->render(event->dma_buf, event->size / (2u * sizeof(int16_t)), false);
    return false;
}

static bruce_result_t i2s_audio_probe(const hal_device_t *device) {
    if (audio_pin(device, "bclk") == I2S_GPIO_UNUSED || audio_pin(device, "lrclk") == I2S_GPIO_UNUSED ||
        audio_pin(device, "data") == I2S_GPIO_UNUSED) return BRUCE_ERR_INVALID_ARGUMENT;
    return BRUCE_OK;
}

static bruce_result_t es8311_probe(const hal_device_t *device) {
    if (hal_i2c_bus(device->bus) == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    return i2s_audio_probe(device);
}

static bruce_result_t i2s_audio_start(const hal_device_t *device, hal_audio_render_t render) {
    i2s_audio_state_t *state = device->state->data;
    if (state != NULL) {
        if (state->running) return BRUCE_OK;
        if (i2s_channel_enable(state->channel) != ESP_OK) return BRUCE_ERR_INTERNAL;
        state->running = true;
        return BRUCE_OK;
    }

    state = heap_caps_calloc(1, sizeof(*state), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (state == NULL) return BRUCE_ERR_NO_MEMORY;
    state->render = render;
    i2s_chan_config_t channel_config = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    channel_config.dma_desc_num = I2S_AUDIO_DMA_DESCRIPTORS;
    channel_config.dma_frame_num = HAL_AUDIO_BLOCK_FRAMES;
    channel_config.auto_clear_after_cb = false;
    if (i2s_new_channel(&channel_config, &state->channel, NULL) != ESP_OK) {
        free(state);
        return BRUCE_ERR_BUSY;
    }

    i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(HAL_AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = audio_pin(device, "mclk"),
            .bclk = audio_pin(device, "bclk"),
            .ws = audio_pin(device, "lrclk"),
            .dout = audio_pin(device, "data"),
            .din = I2S_GPIO_UNUSED,
        },
    };
    const i2s_event_callbacks_t callbacks = {.on_sent = i2s_audio_sent};
    if (i2s_channel_init_std_mode(state->channel, &config) != ESP_OK ||
        i2s_channel_register_event_callback(state->channel, &callbacks, state) != ESP_OK ||
        i2s_channel_enable(state->channel) != ESP_OK) {
        i2s_del_channel(state->channel);
        free(state);
        ESP_LOGW(TAG, "i2s: channel setup failed");
        return BRUCE_ERR_INTERNAL;
    }
    device->state->data = state;
    state->running = true;
    return BRUCE_OK;
}

static bool i2s_audio_running(const hal_device_t *device) {
    const i2s_audio_state_t *state = device->state->data;
    return state != NULL && state->running;
}

static void i2s_audio_idle(const hal_device_t *device) {
    i2s_audio_state_t *state = device->state->data;
    if (state != NULL && state->running && i2s_channel_disable(state->channel) == ESP_OK)
        state->running = false;
}

static bruce_result_t es8311_start(const hal_device_t *device, hal_audio_render_t render) {
    if (i2s_audio_running(device)) return BRUCE_OK;
    bruce_result_t result = i2s_audio_start(device, render);
    if (result == BRUCE_OK) (void)es8311_enable(device, audio_pin(device, "mclk") != I2S_GPIO_UNUSED);
    return result;
}

static const hal_audio_api_t i2s_audio_api = {
    .pcm_start = i2s_audio_start,
    .pcm_running = i2s_audio_running,
    .pcm_idle = i2s_audio_idle,
};

const hal_driver_t i2s_audio_driver = {
    .name = "i2s-audio",
    .class_id = HAL_CLASS_AUDIO,
    .probe = i2s_audio_probe,
    .api = &i2s_audio_api,
};

static const hal_audio_api_t es8311_audio_api = {
    .pcm_start = es8311_start,
    .pcm_running = i2s_audio_running,
    .pcm_idle = i2s_audio_idle,
};

const hal_driver_t es8311_audio_driver = {
    .name = "es8311",
    .class_id = HAL_CLASS_AUDIO,
    .probe = es8311_probe,
    .api = &es8311_audio_api,
};
