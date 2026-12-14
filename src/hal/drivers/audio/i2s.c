#include "hal/drivers/audio/i2s.h"

#include <stdlib.h>
#include <string.h>

#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "hal/hal_audio.h"
#include "hal/hal_i2c.h"
#include "sdkconfig.h"

#define TAG "hal_audio_i2s"
#define I2S_AUDIO_DMA_DESCRIPTORS 6u

typedef struct {
    i2s_chan_handle_t tx;
    i2s_chan_handle_t rx; /* Only once something recorded. */
    hal_audio_render_t render;
    hal_audio_capture_t capture;
    volatile bool playing;
    bool recording;
    bool clocked; /* tx runs: to play, or for the clocks rx takes from it. */
} i2s_audio_state_t;

static bruce_result_t es8311_write(const hal_device_t *device, const uint8_t (*registers)[2], size_t count) {
    i2c_master_dev_handle_t dev;
    const hal_i2c_master_config_t *bus = device->bus->config;
    if (hal_i2c_open(device, bus->speed_hz, &dev) != BRUCE_OK) {
        ESP_LOGW(TAG, "es8311: board I2C bus unavailable");
        return BRUCE_ERR_NOT_INITIALIZED;
    }
    esp_err_t error = ESP_OK;
    for (size_t i = 0; error == ESP_OK && i < count; ++i) {
        error = i2c_master_transmit(dev, registers[i], sizeof(registers[i]), 100);
        if (error != ESP_OK) ESP_LOGW(TAG, "es8311: write %02X failed (%s)", registers[i][0], esp_err_to_name(error));
    }
    (void)i2c_master_bus_rm_device(dev);
    return error == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
}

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
    return es8311_write(device, configuration, sizeof(configuration) / sizeof(configuration[0]));
}

/* The ADC is powered with the rest; recording needs its clock, which the
 * BCLK-only setup leaves off, and its volume, which resets to mute. */
static bruce_result_t es8311_record(const hal_device_t *device, bool on, bool has_mclk) {
    const uint8_t configuration[][2] = {
        {0x01, has_mclk ? 0x3F : on ? 0xBF : 0xB5},
        {0x17, on ? 0xBF : 0x00}, /* ADC volume: 0 dB or mute. */
    };
    return es8311_write(device, configuration, sizeof(configuration) / sizeof(configuration[0]));
}

static gpio_num_t audio_pin(const hal_device_t *device, const char *role) {
    const hal_pin_t *pin = hal_device_pin(device, role);
    return pin != NULL && pin->controller == NULL ? (gpio_num_t)pin->number : I2S_GPIO_UNUSED;
}

static bool IRAM_ATTR i2s_audio_sent(i2s_chan_handle_t channel, i2s_event_data_t *event, void *context) {
    (void)channel;
    i2s_audio_state_t *state = context;
    if (state->playing) state->render(event->dma_buf, event->size / (2u * sizeof(int16_t)), false);
    else memset(event->dma_buf, 0, event->size);
    return false;
}

static bool IRAM_ATTR i2s_audio_received(i2s_chan_handle_t channel, i2s_event_data_t *event, void *context) {
    (void)channel;
    i2s_audio_state_t *state = context;
    state->capture(event->dma_buf, event->size / (2u * sizeof(int16_t)), 2);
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

static void i2s_audio_close(i2s_audio_state_t *state) {
    if (state->rx != NULL) {
        if (state->recording) (void)i2s_channel_disable(state->rx);
        (void)i2s_del_channel(state->rx);
    }
    if (state->tx != NULL) {
        if (state->clocked) (void)i2s_channel_disable(state->tx);
        (void)i2s_del_channel(state->tx);
    }
    state->tx = state->rx = NULL;
    state->recording = state->clocked = false;
}

/* Port 0 alone can read a PDM microphone, so leave it free if possible. */
static esp_err_t i2s_audio_new_channel(i2s_audio_state_t *state, bool record) {
    i2s_chan_config_t config = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    config.dma_desc_num = I2S_AUDIO_DMA_DESCRIPTORS;
    config.dma_frame_num = HAL_AUDIO_BLOCK_FRAMES;
    config.auto_clear_after_cb = false;
#if CONFIG_IDF_TARGET_ESP32 || CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32P4 /* More than one port. */
    config.id = I2S_NUM_1;
    if (i2s_new_channel(&config, &state->tx, record ? &state->rx : NULL) == ESP_OK) return ESP_OK;
    config.id = I2S_NUM_AUTO;
#endif
    return i2s_new_channel(&config, &state->tx, record ? &state->rx : NULL);
}

/* Runs the clocks. Both directions of a port are set up together, so the
 * first recording sets it up again, pausing playback for a moment. */
static bruce_result_t i2s_audio_clock(const hal_device_t *device, bool record) {
    i2s_audio_state_t *state = device->state->data;
    if (state == NULL) {
        state = heap_caps_calloc(1, sizeof(*state), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (state == NULL) return BRUCE_ERR_NO_MEMORY;
        device->state->data = state;
    }
    if (record && state->rx == NULL) i2s_audio_close(state);
    if (state->tx == NULL) {
        if (i2s_audio_new_channel(state, record) != ESP_OK) return BRUCE_ERR_BUSY;
        i2s_std_config_t config = {
            .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(HAL_AUDIO_SAMPLE_RATE),
            .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
            .gpio_cfg = {
                .mclk = audio_pin(device, "mclk"),
                .bclk = audio_pin(device, "bclk"),
                .ws = audio_pin(device, "lrclk"),
                .dout = audio_pin(device, "data"),
                .din = record ? audio_pin(device, "data_in") : I2S_GPIO_UNUSED,
            },
        };
        const i2s_event_callbacks_t sent = {.on_sent = i2s_audio_sent};
        const i2s_event_callbacks_t received = {.on_recv = i2s_audio_received};
        if (i2s_channel_init_std_mode(state->tx, &config) != ESP_OK ||
            i2s_channel_register_event_callback(state->tx, &sent, state) != ESP_OK ||
            (record && (i2s_channel_init_std_mode(state->rx, &config) != ESP_OK ||
                        i2s_channel_register_event_callback(state->rx, &received, state) != ESP_OK))) {
            i2s_audio_close(state);
            ESP_LOGW(TAG, "i2s: channel setup failed");
            return BRUCE_ERR_INTERNAL;
        }
    }
    if (!state->clocked && i2s_channel_enable(state->tx) != ESP_OK) return BRUCE_ERR_INTERNAL;
    state->clocked = true;
    return BRUCE_OK;
}

static bool i2s_audio_clocked(const hal_device_t *device) {
    const i2s_audio_state_t *state = device->state->data;
    return state != NULL && state->clocked;
}

static bruce_result_t i2s_audio_start(const hal_device_t *device, hal_audio_render_t render) {
    bruce_result_t result = i2s_audio_clock(device, false);
    if (result != BRUCE_OK) return result;
    i2s_audio_state_t *state = device->state->data;
    state->render = render;
    state->playing = true;
    return BRUCE_OK;
}

static bool i2s_audio_running(const hal_device_t *device) {
    const i2s_audio_state_t *state = device->state->data;
    return state != NULL && state->playing;
}

static void i2s_audio_idle(const hal_device_t *device) {
    i2s_audio_state_t *state = device->state->data;
    if (state == NULL) return;
    state->playing = false;
    if (state->clocked && !state->recording && i2s_channel_disable(state->tx) == ESP_OK) state->clocked = false;
}

static void i2s_audio_release(const hal_device_t *device) {
    i2s_audio_idle(device);
    i2s_audio_state_t *state = device->state->data;
    if (state != NULL && !state->recording) i2s_audio_close(state);
}

static bruce_result_t es8311_start(const hal_device_t *device, hal_audio_render_t render) {
    bool clocked = i2s_audio_clocked(device);
    bruce_result_t result = i2s_audio_start(device, render);
    if (result == BRUCE_OK && !clocked) (void)es8311_enable(device, audio_pin(device, "mclk") != I2S_GPIO_UNUSED);
    return result;
}

static bruce_result_t es8311_capture_start(const hal_device_t *device, hal_audio_capture_t capture) {
    if (audio_pin(device, "data_in") == I2S_GPIO_UNUSED) return BRUCE_ERR_UNSUPPORTED;
    const i2s_audio_state_t *before = device->state->data;
    bool ready = before != NULL && before->clocked && before->rx != NULL;
    bool has_mclk = audio_pin(device, "mclk") != I2S_GPIO_UNUSED;
    bruce_result_t result = i2s_audio_clock(device, true);
    if (result != BRUCE_OK) return result;
    i2s_audio_state_t *state = device->state->data;
    if (!ready) result = es8311_enable(device, has_mclk);
    if (result == BRUCE_OK) result = es8311_record(device, true, has_mclk);
    state->capture = capture;
    if (result == BRUCE_OK && i2s_channel_enable(state->rx) != ESP_OK) result = BRUCE_ERR_INTERNAL;
    if (result == BRUCE_OK) state->recording = true;
    else if (!state->playing) i2s_audio_idle(device);
    return result;
}

static void es8311_capture_stop(const hal_device_t *device) {
    i2s_audio_state_t *state = device->state->data;
    (void)i2s_channel_disable(state->rx);
    state->recording = false;
    (void)es8311_record(device, false, audio_pin(device, "mclk") != I2S_GPIO_UNUSED);
    if (!state->playing) i2s_audio_idle(device);
}

static const hal_audio_api_t i2s_audio_api = {
    .pcm_start = i2s_audio_start,
    .pcm_running = i2s_audio_running,
    .pcm_idle = i2s_audio_idle,
    .pcm_release = i2s_audio_release,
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
    .pcm_release = i2s_audio_release,
    .capture_start = es8311_capture_start,
    .capture_stop = es8311_capture_stop,
};

const hal_driver_t es8311_audio_driver = {
    .name = "es8311",
    .class_id = HAL_CLASS_AUDIO,
    .probe = es8311_probe,
    .api = &es8311_audio_api,
};
