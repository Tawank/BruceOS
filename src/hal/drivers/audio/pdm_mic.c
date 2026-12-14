#include "hal/drivers/audio/pdm_mic.h"

#include "soc/soc_caps.h"

#if SOC_I2S_SUPPORTS_PDM_RX
#include "driver/i2s_pdm.h"
#include "sdkconfig.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "hal/hal_audio.h"

#define TAG "hal_pdm_mic"
#define PDM_MIC_DMA_DESCRIPTORS 6u
#define PDM_MIC_DEFAULT_GAIN 4
#define PDM_MIC_OFFSET_SHIFT 9 /* High-pass at about 15 Hz. */

typedef struct {
    i2s_chan_handle_t channel;
    hal_audio_capture_t capture;
    int32_t offset; /* The microphone's DC level, in 1/256 of a sample. */
    int32_t gain;
} pdm_mic_state_t;

/* Takes the DC level out before the gain, which it would otherwise saturate. */
static bool IRAM_ATTR pdm_mic_received(i2s_chan_handle_t channel, i2s_event_data_t *event, void *context) {
    (void)channel;
    pdm_mic_state_t *state = context;
    int16_t *samples = event->dma_buf;
    size_t count = event->size / sizeof(*samples);
#if CONFIG_IDF_TARGET_ESP32
    /* This chip stores every two 16-bit mono samples the wrong way round. */
    for (size_t i = 0; i + 1u < count; i += 2u) {
        int16_t first = samples[i];
        samples[i] = samples[i + 1u];
        samples[i + 1u] = first;
    }
#endif
    for (size_t i = 0; i < count; ++i) {
        state->offset += (samples[i] * 256 - state->offset) >> PDM_MIC_OFFSET_SHIFT;
        int32_t value = (samples[i] - (state->offset >> 8)) * state->gain;
        samples[i] = value > INT16_MAX ? INT16_MAX : value < INT16_MIN ? INT16_MIN : (int16_t)value;
    }
    state->capture(samples, count, 1);
    return false;
}

static bruce_result_t pdm_mic_probe(const hal_device_t *device) {
    const hal_pin_t *clock = hal_device_pin(device, "clock"), *data = hal_device_pin(device, "data");
    return clock != NULL && clock->controller == NULL && data != NULL && data->controller == NULL
               ? BRUCE_OK
               : BRUCE_ERR_INVALID_ARGUMENT;
}

static bruce_result_t pdm_mic_start(const hal_device_t *device, hal_audio_capture_t capture) {
    const pdm_mic_config_t *settings = device->config;
    pdm_mic_state_t *state = heap_caps_calloc(1, sizeof(*state), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (state == NULL) return BRUCE_ERR_NO_MEMORY;
    state->capture = capture;
    state->gain = settings != NULL && settings->gain != 0 ? settings->gain : PDM_MIC_DEFAULT_GAIN;
    /* PDM input works on port 0 only. */
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_desc_num = PDM_MIC_DMA_DESCRIPTORS;
    channel.dma_frame_num = HAL_AUDIO_BLOCK_FRAMES;
    if (i2s_new_channel(&channel, NULL, &state->channel) != ESP_OK) {
        heap_caps_free(state);
        return BRUCE_ERR_BUSY;
    }
    const i2s_pdm_rx_config_t config = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(HAL_AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .clk = hal_device_pin(device, "clock")->number,
            .din = hal_device_pin(device, "data")->number,
        },
    };
    const i2s_event_callbacks_t callbacks = {.on_recv = pdm_mic_received};
    if (i2s_channel_init_pdm_rx_mode(state->channel, &config) != ESP_OK ||
        i2s_channel_register_event_callback(state->channel, &callbacks, state) != ESP_OK ||
        i2s_channel_enable(state->channel) != ESP_OK) {
        (void)i2s_del_channel(state->channel);
        heap_caps_free(state);
        ESP_LOGW(TAG, "channel setup failed");
        return BRUCE_ERR_INTERNAL;
    }
    device->state->data = state;
    return BRUCE_OK;
}

/* Deletes the channel, so a speaker on the same pins can have them back. */
static void pdm_mic_stop(const hal_device_t *device) {
    pdm_mic_state_t *state = device->state->data;
    device->state->data = NULL;
    (void)i2s_channel_disable(state->channel);
    (void)i2s_del_channel(state->channel);
    heap_caps_free(state);
}

static const hal_audio_api_t pdm_mic_api = {.capture_start = pdm_mic_start, .capture_stop = pdm_mic_stop};

const hal_driver_t pdm_mic_driver = {
    .name = "pdm-mic",
    .class_id = HAL_CLASS_AUDIO,
    .probe = pdm_mic_probe,
    .api = &pdm_mic_api,
};
#endif
