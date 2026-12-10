#include "core_sdk/audio.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_codec_lib.h"
#include "core/config/config.h"
#include "core/lib/lib.h"
#include "core/process/process.h"
#include "core_sdk/http.h"
#include "core_sdk/memory.h"
#include "core_sdk/permission.h"
#include "core_sdk/runtime.h"
#include "audio_power.h"
#include "core_sdk/storage.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "esp_audio_codec_version.h"
#include "esp_audio_simple_player.h"
#include "esp_gmf_err.h"
#include "esp_gmf_oal_mem.h"
#include "esp_log.h"
#include "esp_system.h"

#define TAG "bruce_audio"

#if CONFIG_BRUCE_AUDIO_BACKEND_I2S
#if CONFIG_BRUCE_AUDIO_ES8311_CODEC
#include "core/device/board_i2c.h"
#include "hal/hal_i2c.h"
#endif
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#define AUDIO__I2S_SAMPLE_RATE 48000u
#define AUDIO__I2S_BCLK_GPIO ((gpio_num_t)CONFIG_BRUCE_AUDIO_I2S_BCLK_GPIO)
#define AUDIO__I2S_DATA_GPIO ((gpio_num_t)CONFIG_BRUCE_AUDIO_I2S_DATA_GPIO)
#define AUDIO__I2S_LRCLK_GPIO ((gpio_num_t)CONFIG_BRUCE_AUDIO_I2S_LRCLK_GPIO)
#define AUDIO__I2S_MCLK_GPIO ((gpio_num_t)CONFIG_BRUCE_AUDIO_I2S_MCLK_GPIO)
#elif CONFIG_BRUCE_AUDIO_BACKEND_LEDC_BUZZER
#include "driver/ledc.h"
#include "soc/soc_caps.h"
#define AUDIO__OUTPUT_GPIO CONFIG_BRUCE_AUDIO_BUZZER_GPIO
#define AUDIO__LEDC_MODE LEDC_LOW_SPEED_MODE
#define AUDIO__LEDC_TIMER LEDC_TIMER_1
#define AUDIO__LEDC_CHANNEL LEDC_CHANNEL_6
#define AUDIO__MAX_FREQUENCY_13_BIT_HZ 9765u
#endif

#define AUDIO__MAX_ASYNC_TONES 4u
#define AUDIO__PRODUCER_TASK_PRIORITY (tskIDLE_PRIORITY + 4u)
/* esp_audio_simple_player's own decode task (MP3 decode + resample +
 * channel/bit conversion) is CPU-heavy enough to stay runnable back-to-back
 * for whole seconds at a time once its input ring is primed -- at
 * AUDIO__PRODUCER_TASK_PRIORITY (reserved for work that must preempt
 * everything to protect the I2S ring's ~85ms headroom) that starved the
 * idle task (task watchdog) and the UI/shell below it. It only needs to
 * stay ahead of audio__mp3_play_blocking()'s own drain loop on average, not
 * preempt it, so it runs below ordinary foreground-app priority instead. */
#define AUDIO__MP3_DECODE_TASK_PRIORITY (tskIDLE_PRIORITY + 1u)

typedef struct {
    uint32_t frequency_hz;
    uint32_t duration_ms;
    uint32_t volume;
} audio__tone_params_t;

static StaticSemaphore_t s_audio_mutex_storage;
static SemaphoreHandle_t s_audio_mutex;
static StaticSemaphore_t s_tone_mutex_storage;
static SemaphoreHandle_t s_tone_mutex; /* serializes tones against each other only */
static portMUX_TYPE s_audio_init_mux = portMUX_INITIALIZER_UNLOCKED;
static size_t s_async_tone_count;

/* Streaming-PCM state (audio__stream_open/write/close below). Up to
 * AUDIO__STREAM_SLOTS streams may be open at once, one per process; on the
 * I2S backend they are summed by the I2S "buffer sent" callback (see
 * audio__i2s_on_sent()). Slot ownership is guarded by s_audio_mutex; the
 * real-time fields are lock-free (each ring has exactly one producer, the
 * owning process, and one consumer, the I2S callback). */
#define AUDIO__STREAM_SLOTS 4u

typedef struct {
    atomic_bool active;
    atomic_uint_fast32_t write_cursor;
    atomic_uint_fast32_t read_cursor;
    int16_t *ring; /* AUDIO__STREAM_RING_FRAMES frames of `channels` samples; I2S backend only. */
    bruce_process_id_t owner;
    bruce_resource_id_t resource;
    uint8_t channels;
} audio__slot_t;

static audio__slot_t s_slots[AUDIO__STREAM_SLOTS];

static void audio__ensure_mutex(void) {
    if (s_audio_mutex != NULL) return;
    portENTER_CRITICAL(&s_audio_init_mux);
    if (s_audio_mutex == NULL) {
        s_tone_mutex = xSemaphoreCreateMutexStatic(&s_tone_mutex_storage);
        s_audio_mutex = xSemaphoreCreateMutexStatic(&s_audio_mutex_storage);
    }
    portEXIT_CRITICAL(&s_audio_init_mux);
}

#if CONFIG_BRUCE_AUDIO_BACKEND_I2S && !CONFIG_BRUCE_QEMU_TEST_MODE
static i2s_chan_handle_t s_i2s_tx_channel;
static bool s_i2s_tx_ready;
static bool s_i2s_tx_stopped; /* Clocks stopped while silent (audio__power_idle()). */
static uint64_t s_i2s_used_at;

#if CONFIG_BRUCE_AUDIO_ES8311_CODEC
/* DAC-only bring-up of the ES8311 as an I2S slave, 48 kHz 16-bit, after
 * Espressif's esp_codec_dev es8311 driver. Talks to the board I2C bus
 * directly, like the other core drivers, so it works from whichever process
 * plays the first sound. Needs the I2S clocks already running. */
static bruce_result_t audio__es8311_enable(void) {
    static const uint8_t configuration[][2] = {
        {0x44, 0x08}, /* I2C noise immunity (written twice, as the datasheet asks). */
        {0x44, 0x08},
        {0x01, 0x30}, {0x02, 0x00}, {0x03, 0x10}, {0x16, 0x24}, {0x04, 0x10}, {0x05, 0x00},
        {0x0B, 0x00}, {0x0C, 0x00}, {0x10, 0x1F}, {0x11, 0x7F}, /* Reference and analog power. */
        {0x00, 0x80}, /* Slave mode, power on. */
#if CONFIG_BRUCE_AUDIO_I2S_MCLK_GPIO >= 0
        {0x01, 0x3F}, /* Clock source is the MCLK pin (256 fs), all clocks on. */
        {0x02, 0x00}, /* No pre-divider or multiplier. */
#else
        {0x01, 0xB5}, /* Clock source is BCLK. */
        {0x02, 0x18}, /* BCLK (32 fs) x 8 = 256 fs. */
#endif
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
    /* board.c's "codec", on whichever of its buses it sits; else 0x18 on the board I2C bus. */
    const hal_device_t *codec = hal_device_find("codec");
    i2c_master_dev_handle_t dev = NULL;
    if (codec != NULL) {
        if (hal_i2c_open(codec, board_i2c__speed_hz(), &dev) != BRUCE_OK) dev = NULL;
    } else {
        i2c_master_bus_handle_t bus = board_i2c__acquire();
        i2c_device_config_t device_config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = 0x18,
            .scl_speed_hz = board_i2c__speed_hz(),
        };
        if (bus == NULL || i2c_master_bus_add_device(bus, &device_config, &dev) != ESP_OK) dev = NULL;
    }
    if (dev == NULL) {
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
#endif

/* Pinned explicitly rather than relying on IDF's I2S_CHANNEL_DEFAULT_CONFIG. */
#define AUDIO__I2S_DMA_DESC_COUNT 6u
#define AUDIO__I2S_DMA_FRAME_COUNT 240u
#define AUDIO__STREAM_RING_FRAMES 4096u /* power of two: cursors wrap with a mask */
#define AUDIO__STREAM_RING_MASK (AUDIO__STREAM_RING_FRAMES - 1u)
#define AUDIO__GAIN_UNITY 32768u        /* Q15 */
/* The ring is read from the I2S ISR, which may only touch PSRAM when it is not IRAM-safe. */
#if CONFIG_SPIRAM && !CONFIG_I2S_ISR_IRAM_SAFE
#define AUDIO__STREAM_RING_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#else
#define AUDIO__STREAM_RING_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
#endif

/* Mixer state. The I2S callback refills every DMA buffer as soon as it has
 * been sent, so the channel never replays stale audio and always drives a
 * defined (silent, when nothing is playing) signal -- which is what keeps the
 * amp from hissing on a floating line (see audio__i2s_ensure_channel_locked()).
 *
 * s_master_gain: the user's volume as Q15 (see audio__set_master_volume()),
 * applied once to the sum rather than per sample in every producer.
 * s_isr_ticks: bumped at the end of every callback; stream teardown waits
 * for it to move before freeing a ring.
 * The tone voice is a square wave synthesized in the callback: the producer
 * sets step/phase and then arms it by storing a nonzero s_tone_frames, and the
 * callback counts that down to zero. */
static int32_t s_mix_acc[AUDIO__I2S_DMA_FRAME_COUNT * 2u];
static atomic_uint_fast32_t s_master_gain = AUDIO__GAIN_UNITY;
static atomic_uint_fast32_t s_isr_ticks;
static atomic_uint_fast32_t s_tone_frames;
static uint32_t s_tone_step;
static uint32_t s_tone_phase;

/* Loudness is perceived logarithmically, so a linear gain leaves most of the
 * slider sounding the same (50% is only -6 dB on a full-scale square tone).
 * Squaring spreads it out: 50% is -12 dB, 10% is -40 dB. */
static void audio__set_master_volume(int volume) {
    if (volume > 100) volume = 100;
    if (volume < 0) volume = 0;
    uint32_t gain = ((uint32_t)(volume * volume) * AUDIO__GAIN_UNITY) / 10000u;
    atomic_store_explicit(&s_master_gain, gain, memory_order_relaxed);
}

static bool IRAM_ATTR audio__i2s_on_sent(i2s_chan_handle_t handle, i2s_event_data_t *event, void *context) {
    (void)handle;
    (void)context;
    int16_t *output = event->dma_buf;
    uint32_t frames = event->size / (2u * sizeof(*output));
    if (frames > AUDIO__I2S_DMA_FRAME_COUNT) frames = AUDIO__I2S_DMA_FRAME_COUNT;
    bool mixed = false;

    for (uint32_t s = 0; s < AUDIO__STREAM_SLOTS; ++s) {
        audio__slot_t *slot = &s_slots[s];
        if (!atomic_load_explicit(&slot->active, memory_order_acquire)) continue;
        uint32_t read_cursor = atomic_load_explicit(&slot->read_cursor, memory_order_relaxed);
        uint32_t write_cursor = atomic_load_explicit(&slot->write_cursor, memory_order_acquire);
        uint32_t available = write_cursor - read_cursor;
        if (available > AUDIO__STREAM_RING_FRAMES) available = 0;
        if (available > frames) available = frames;
        if (available == 0) continue;
        if (!mixed) {
            memset(s_mix_acc, 0, frames * 2u * sizeof(s_mix_acc[0]));
            mixed = true;
        }
        const int16_t *ring = slot->ring;
        int32_t *acc = s_mix_acc;
        if (slot->channels == 2u) {
            for (uint32_t i = 0; i < available; ++i) {
                uint32_t index = ((read_cursor + i) & AUDIO__STREAM_RING_MASK) * 2u;
                acc[i * 2u] += ring[index];
                acc[i * 2u + 1u] += ring[index + 1u];
            }
        } else {
            for (uint32_t i = 0; i < available; ++i) {
                int32_t sample = ring[(read_cursor + i) & AUDIO__STREAM_RING_MASK];
                acc[i * 2u] += sample;
                acc[i * 2u + 1u] += sample;
            }
        }
        atomic_store_explicit(&slot->read_cursor, read_cursor + available, memory_order_release);
    }

    uint32_t tone_frames = atomic_load_explicit(&s_tone_frames, memory_order_acquire);
    if (tone_frames != 0) {
        if (!mixed) {
            memset(s_mix_acc, 0, frames * 2u * sizeof(s_mix_acc[0]));
            mixed = true;
        }
        uint32_t count = tone_frames < frames ? tone_frames : frames;
        uint32_t phase = s_tone_phase;
        for (uint32_t i = 0; i < count; ++i) {
            int32_t sample = phase < AUDIO__I2S_SAMPLE_RATE / 2u ? INT16_MAX : -INT16_MAX;
            s_mix_acc[i * 2u] += sample;
            s_mix_acc[i * 2u + 1u] += sample;
            phase += s_tone_step;
            if (phase >= AUDIO__I2S_SAMPLE_RATE) phase -= AUDIO__I2S_SAMPLE_RATE;
        }
        s_tone_phase = phase;
        atomic_store_explicit(&s_tone_frames, tone_frames - count, memory_order_release);
    }

    if (!mixed) {
        memset(output, 0, frames * 2u * sizeof(*output));
    } else {
        int32_t gain = (int32_t)atomic_load_explicit(&s_master_gain, memory_order_relaxed);
        for (uint32_t i = 0; i < frames * 2u; ++i) {
            int32_t value = s_mix_acc[i];
            if (value > INT16_MAX) value = INT16_MAX;
            else if (value < INT16_MIN) value = INT16_MIN;
            if (gain != (int32_t)AUDIO__GAIN_UNITY) value = (value * gain) >> 15;
            output[i] = (int16_t)value;
        }
    }
    atomic_fetch_add_explicit(&s_isr_ticks, 1u, memory_order_release);
    return false;
}

/* Lazily creates and enables the one persistent TX channel, reused by every
 * tone and stream instead of being torn down between them.
 *
 * It used to be created and deleted around every tone. i2s_del_channel()
 * releases the BCLK/WS/DOUT GPIOs back to floating inputs, and the board's
 * I2S amplifier apparently free-runs off noise on a floating clock/data line
 * rather than muting -- the "speaker keeps hissing until power-cycled"
 * report. Keeping the channel enabled for good means those pins are always
 * actively driven, with real audio or with the silence audio__i2s_on_sent()
 * writes whenever nothing is playing. */
static bruce_result_t audio__i2s_ensure_channel_locked(void) {
    s_i2s_used_at = runtime__now();
    if (s_i2s_tx_ready && s_i2s_tx_stopped) {
        if (i2s_channel_enable(s_i2s_tx_channel) != ESP_OK) return BRUCE_ERR_INTERNAL;
        s_i2s_tx_stopped = false;
#if CONFIG_BRUCE_AUDIO_ES8311_CODEC
        (void)audio__es8311_enable();
#endif
    }
    if (s_i2s_tx_ready) return BRUCE_OK;

    i2s_chan_config_t channel_config = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    channel_config.dma_desc_num = AUDIO__I2S_DMA_DESC_COUNT;
    channel_config.dma_frame_num = AUDIO__I2S_DMA_FRAME_COUNT;
    channel_config.auto_clear_after_cb = false;
    if (i2s_new_channel(&channel_config, &s_i2s_tx_channel, NULL) != ESP_OK) return BRUCE_ERR_BUSY;

    i2s_std_config_t config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO__I2S_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
                     .mclk = CONFIG_BRUCE_AUDIO_I2S_MCLK_GPIO >= 0 ? AUDIO__I2S_MCLK_GPIO : I2S_GPIO_UNUSED,
                     .bclk = AUDIO__I2S_BCLK_GPIO,
                     .ws = AUDIO__I2S_LRCLK_GPIO,
                     .dout = AUDIO__I2S_DATA_GPIO,
                     .din = I2S_GPIO_UNUSED,
                     .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            }, },
    };
    const i2s_event_callbacks_t callbacks = {.on_sent = audio__i2s_on_sent};
    if (i2s_channel_init_std_mode(s_i2s_tx_channel, &config) != ESP_OK ||
        i2s_channel_register_event_callback(s_i2s_tx_channel, &callbacks, NULL) != ESP_OK ||
        i2s_channel_enable(s_i2s_tx_channel) != ESP_OK) {
        i2s_del_channel(s_i2s_tx_channel);
        s_i2s_tx_channel = NULL;
        ESP_LOGW(TAG, "i2s: channel setup failed");
        return BRUCE_ERR_INTERNAL;
    }
#if CONFIG_BRUCE_AUDIO_ES8311_CODEC
    /* Configured with the clocks already running; a failure leaves the channel up and is only logged. */
    (void)audio__es8311_enable();
#endif
    s_i2s_tx_ready = true;
    return BRUCE_OK;
}

/* Plays one tone through the mixer's tone voice and waits it out. Tones are
 * serialized against each other by s_tone_mutex only -- never s_audio_mutex,
 * so a long tone can't block stream open/close -- and they mix over any open
 * streams instead of excluding them. */
static bruce_result_t audio__play_i2s(const audio__tone_params_t *params) {
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    bruce_result_t result = audio__i2s_ensure_channel_locked();
    xSemaphoreGive(s_audio_mutex);
    if (result != BRUCE_OK) return result;

    xSemaphoreTake(s_tone_mutex, portMAX_DELAY);
    audio__set_master_volume((int)params->volume);
    s_tone_step = params->frequency_hz;
    s_tone_phase = 0;
    atomic_store_explicit(&s_tone_frames, (AUDIO__I2S_SAMPLE_RATE * params->duration_ms) / 1000u,
                          memory_order_release);
    vTaskDelay(pdMS_TO_TICKS(params->duration_ms));
    while (atomic_load_explicit(&s_tone_frames, memory_order_acquire) != 0) vTaskDelay(1);
    xSemaphoreGive(s_tone_mutex);
    return BRUCE_OK;
}

/* Tears down a stream slot, best-effort. Called from audio__stream_close()
 * and from the automatic per-process resource cleanup; s_audio_mutex must be
 * held. The ring is only freed once the I2S callback has run again after the
 * slot went inactive, so it can never be reading freed memory. */
static void audio__slot_teardown_locked(audio__slot_t *slot) {
    atomic_store(&slot->active, false);
    if (s_i2s_tx_ready && !s_i2s_tx_stopped) {
        uint32_t ticks = atomic_load(&s_isr_ticks);
        for (int wait = 0; wait < 10 && atomic_load(&s_isr_ticks) == ticks; ++wait) vTaskDelay(1);
    }
    heap_caps_free(slot->ring);
    slot->ring = NULL;
    slot->owner = BRUCE_PROCESS_ID_INVALID;
    slot->resource = BRUCE_RESOURCE_ID_INVALID;
    slot->channels = 0;
}
#else
#define audio__set_master_volume(volume) ((void)(volume))

static void audio__slot_teardown_locked(audio__slot_t *slot) {
    atomic_store(&slot->active, false);
    slot->owner = BRUCE_PROCESS_ID_INVALID;
    slot->resource = BRUCE_RESOURCE_ID_INVALID;
    slot->channels = 0;
}
#endif

static audio__slot_t *audio__slot_for_caller(void) {
    bruce_process_id_t id = process__current_id();
    for (uint32_t i = 0; i < AUDIO__STREAM_SLOTS; ++i) {
        if (atomic_load_explicit(&s_slots[i].active, memory_order_acquire) && s_slots[i].owner == id)
            return &s_slots[i];
    }
    return NULL;
}

static bruce_result_t audio__play(const audio__tone_params_t *params) {
    /* Force-kill must not delete this task while it holds s_audio_mutex or has
     * the I2S/LEDC peripheral enabled: that would leave the speaker driving its
     * last DMA buffer/duty cycle forever and deadlock every later audio__tone()
     * call on the now-unreleasable mutex. operation_begin/end makes
     * process__kill() wait for audio__play() to finish its own teardown first. */
    if (!process_registry__operation_begin()) return BRUCE_ERR_CANCELLED;
    audio__ensure_mutex();
#if !(CONFIG_BRUCE_AUDIO_BACKEND_I2S && !CONFIG_BRUCE_QEMU_TEST_MODE)
    /* I2S tones mix alongside streams and serialize on s_tone_mutex instead. */
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
#endif

#if CONFIG_BRUCE_QEMU_TEST_MODE
    vTaskDelay(pdMS_TO_TICKS(params->duration_ms));
    bruce_result_t result = BRUCE_OK;
#elif CONFIG_BRUCE_AUDIO_BACKEND_I2S
    bruce_result_t result = audio__play_i2s(params);
#elif CONFIG_BRUCE_AUDIO_BACKEND_LEDC_BUZZER
    ledc_timer_bit_t resolution =
        params->frequency_hz <= AUDIO__MAX_FREQUENCY_13_BIT_HZ ? LEDC_TIMER_13_BIT : LEDC_TIMER_10_BIT;
    uint32_t half_duty = resolution == LEDC_TIMER_13_BIT ? 4096u : 512u;
    ledc_timer_config_t timer = {
        .speed_mode = AUDIO__LEDC_MODE,
        .duty_resolution = resolution,
        .timer_num = AUDIO__LEDC_TIMER,
        .freq_hz = params->frequency_hz,
#if SOC_LEDC_SUPPORT_APB_CLOCK
        .clk_cfg = LEDC_USE_APB_CLK,
#else
        .clk_cfg = LEDC_USE_PLL_DIV_CLK, /* The ESP32-P4's 80 MHz; its LEDC has no APB clock. */
#endif
    };
    ledc_channel_config_t channel = {
        .gpio_num = AUDIO__OUTPUT_GPIO,
        .speed_mode = AUDIO__LEDC_MODE,
        .channel = AUDIO__LEDC_CHANNEL,
        .timer_sel = AUDIO__LEDC_TIMER,
        .duty = (half_duty * params->volume) / 100u,
        .hpoint = 0,
    };
    bruce_result_t result = BRUCE_OK;
    if (ledc_timer_config(&timer) != ESP_OK || ledc_channel_config(&channel) != ESP_OK) {
        result = BRUCE_ERR_INTERNAL;
    } else {
        vTaskDelay(pdMS_TO_TICKS(params->duration_ms));
        ledc_stop(AUDIO__LEDC_MODE, AUDIO__LEDC_CHANNEL, 0);
    }
    ledc_timer_rst(AUDIO__LEDC_MODE, AUDIO__LEDC_TIMER);
#else
    (void)params;
    bruce_result_t result = BRUCE_OK;
#endif

#if !(CONFIG_BRUCE_AUDIO_BACKEND_I2S && !CONFIG_BRUCE_QEMU_TEST_MODE)
    xSemaphoreGive(s_audio_mutex);
#endif
    process_registry__operation_end();
    return result;
}

static void audio__tone_task(void *context) {
    audio__tone_params_t params = *(audio__tone_params_t *)context;
    free(context);
    (void)audio__play(&params);
    portENTER_CRITICAL(&s_audio_init_mux);
    s_async_tone_count--;
    portEXIT_CRITICAL(&s_audio_init_mux);
    vTaskDelete(NULL);
}

bruce_result_t audio__tone(uint32_t frequency_hz, uint32_t duration_ms, bool non_blocking) {
    if (frequency_hz < BRUCE_AUDIO_MIN_FREQUENCY_HZ || frequency_hz > BRUCE_AUDIO_MAX_FREQUENCY_HZ ||
        duration_ms == 0 || duration_ms > BRUCE_AUDIO_MAX_TONE_DURATION_MS) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }

    bool enabled = false;
    int volume = 0;
    config__get_audio_settings(&enabled, &volume);
    if (!enabled || volume <= 0) return BRUCE_OK;
    if (volume > 100) volume = 100;

    audio__tone_params_t params = {
        .frequency_hz = frequency_hz,
        .duration_ms = duration_ms,
        .volume = (uint32_t)volume,
    };
    if (!non_blocking) return audio__play(&params);

    portENTER_CRITICAL(&s_audio_init_mux);
    if (s_async_tone_count >= AUDIO__MAX_ASYNC_TONES) {
        portEXIT_CRITICAL(&s_audio_init_mux);
        return BRUCE_ERR_RESOURCE_LIMIT;
    }
    s_async_tone_count++;
    portEXIT_CRITICAL(&s_audio_init_mux);

    audio__tone_params_t *task_params = malloc(sizeof(*task_params));
    if (task_params == NULL) {
        portENTER_CRITICAL(&s_audio_init_mux);
        s_async_tone_count--;
        portEXIT_CRITICAL(&s_audio_init_mux);
        return BRUCE_ERR_NO_MEMORY;
    }
    *task_params = params;
    if (xTaskCreate(audio__tone_task, "audio_tone", 4096, task_params, AUDIO__PRODUCER_TASK_PRIORITY, NULL) !=
        pdPASS) {
        free(task_params);
        portENTER_CRITICAL(&s_audio_init_mux);
        s_async_tone_count--;
        portEXIT_CRITICAL(&s_audio_init_mux);
        return BRUCE_ERR_NO_MEMORY;
    }
    return BRUCE_OK;
}

#if CONFIG_BRUCE_AUDIO_BACKEND_I2S && !CONFIG_BRUCE_QEMU_TEST_MODE
#define AUDIO__STREAM_SAMPLE_RATE_HZ AUDIO__I2S_SAMPLE_RATE
#else
/* No PCM-capable backend: audio__stream_write() below is a silent no-op, but
 * a caller (e.g. an emulated sound chip) still needs a nonzero rate to pace
 * its own synthesis against. */
#define AUDIO__STREAM_SAMPLE_RATE_HZ 22050u
#endif

uint32_t audio__stream_sample_rate(void) { return AUDIO__STREAM_SAMPLE_RATE_HZ; }

/* Automatic per-process cleanup: runs if the stream's owner exits or is
 * force-killed without calling audio__stream_close() itself. See the
 * warning on bruce_process_resource_cleanup_t (core/process/process.h) --
 * this must not block on anything other than briefly-held locks, which is
 * exactly what every other process_registry__resource_register() cleanup in
 * Core (spi__cleanup, storage__file_cleanup, ...) already does. */
static void audio__stream_cleanup(void *context) {
    audio__slot_t *slot = context;
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    audio__slot_teardown_locked(slot);
    xSemaphoreGive(s_audio_mutex);
}

bruce_result_t audio__stream_open(uint8_t channels) {
    if (channels != 1 && channels != 2) return BRUCE_ERR_INVALID_ARGUMENT;

    /* Same force-kill protection as audio__play(): opening may block on the
     * mutex/peripheral, and force-kill must wait for that to finish before
     * deleting the task out from under it. */
    if (!process_registry__operation_begin()) return BRUCE_ERR_CANCELLED;
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);

    /* One stream per process; a free slot is any inactive one. */
    bruce_process_id_t id = process__current_id();
    audio__slot_t *slot = NULL;
    bruce_result_t result = BRUCE_OK;
    for (uint32_t i = 0; i < AUDIO__STREAM_SLOTS && result == BRUCE_OK; ++i) {
        if (atomic_load(&s_slots[i].active)) {
            if (s_slots[i].owner == id) result = BRUCE_ERR_BUSY;
        } else if (slot == NULL) {
            slot = &s_slots[i];
        }
    }
    if (result == BRUCE_OK && slot == NULL) result = BRUCE_ERR_BUSY;

#if CONFIG_BRUCE_AUDIO_BACKEND_I2S && !CONFIG_BRUCE_QEMU_TEST_MODE
    if (result == BRUCE_OK) {
        slot->ring = heap_caps_malloc(AUDIO__STREAM_RING_FRAMES * channels * sizeof(*slot->ring),
                                      AUDIO__STREAM_RING_CAPS);
        if (slot->ring == NULL) {
            result = BRUCE_ERR_NO_MEMORY;
        } else {
            result = audio__i2s_ensure_channel_locked();
            if (result != BRUCE_OK) {
                heap_caps_free(slot->ring);
                slot->ring = NULL;
            }
        }
    }
#endif
    if (result == BRUCE_OK) {
        atomic_store(&slot->read_cursor, 0);
        atomic_store(&slot->write_cursor, 0);
        slot->owner = id;
        slot->channels = channels;
        slot->resource = process_registry__resource_register(audio__stream_cleanup, slot);
        atomic_store_explicit(&slot->active, true, memory_order_release);
    }

    xSemaphoreGive(s_audio_mutex);
    process_registry__operation_end();
    return result;
}

size_t audio__stream_writable_frames(void) {
    audio__slot_t *slot = audio__slot_for_caller();
    if (slot == NULL) return 0;
#if CONFIG_BRUCE_AUDIO_BACKEND_I2S && !CONFIG_BRUCE_QEMU_TEST_MODE
    uint32_t write_cursor = atomic_load_explicit(&slot->write_cursor, memory_order_relaxed);
    uint32_t read_cursor = atomic_load_explicit(&slot->read_cursor, memory_order_acquire);
    uint32_t queued = write_cursor - read_cursor;
    return queued >= AUDIO__STREAM_RING_FRAMES ? 0 : AUDIO__STREAM_RING_FRAMES - queued;
#else
    return SIZE_MAX;
#endif
}

size_t audio__stream_write(const int16_t *samples, size_t frame_count) {
    if (samples == NULL || frame_count == 0) return 0;
    audio__slot_t *slot = audio__slot_for_caller();
    if (slot == NULL) return 0;
    bool enabled = false;
    int volume = 0;
    config__get_audio_settings(&enabled, &volume);
    if (!enabled || volume <= 0) return frame_count;
#if CONFIG_BRUCE_AUDIO_BACKEND_I2S && !CONFIG_BRUCE_QEMU_TEST_MODE
    audio__set_master_volume(volume);
    size_t writable = audio__stream_writable_frames();
    if (frame_count < writable) writable = frame_count;
    /* Raw copy in at most two chunks; volume and mixing happen in the I2S callback. */
    size_t channels = slot->channels;
    uint32_t write_cursor = atomic_load_explicit(&slot->write_cursor, memory_order_relaxed);
    size_t index = write_cursor & AUDIO__STREAM_RING_MASK;
    size_t first = AUDIO__STREAM_RING_FRAMES - index;
    if (first > writable) first = writable;
    memcpy(slot->ring + index * channels, samples, first * channels * sizeof(*samples));
    if (writable > first) {
        memcpy(slot->ring, samples + first * channels, (writable - first) * channels * sizeof(*samples));
    }
    atomic_store_explicit(&slot->write_cursor, write_cursor + writable, memory_order_release);
    return writable;
#else
    return frame_count;
#endif
}

bruce_result_t audio__stream_close(void) {
    if (!process_registry__operation_begin()) return BRUCE_ERR_CANCELLED;
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);

    bruce_result_t result = BRUCE_OK;
    bruce_resource_id_t resource = BRUCE_RESOURCE_ID_INVALID;
    audio__slot_t *slot = audio__slot_for_caller();
    if (slot == NULL) {
        result = BRUCE_ERR_INVALID_STATE;
    } else {
        resource = slot->resource;
        audio__slot_teardown_locked(slot);
    }

    xSemaphoreGive(s_audio_mutex);
    if (result == BRUCE_OK && resource != BRUCE_RESOURCE_ID_INVALID) {
        process_registry__resource_release(resource);
    }
    process_registry__operation_end();
    return result;
}

/* File playback (audio__file_play() and friends below) -- see
 * core_sdk/audio.h's own doc comments for the concurrency model.
 * audio__file_play_blocking() below is the actual decode/resample/stream
 * loop; it owns the storage file handle it opens, so it must run to
 * completion on a single process's task (a handle can't cross processes --
 * see core_sdk/storage.h). audio__file_play() itself just validates the
 * path quickly and hands the real work to a dedicated background process
 * via process_registry__create(), so callers get a simple, non-blocking
 * call without needing to know any of that -- same shape as
 * `ffplay song.wav &` in the shell, just done for them. pause/seek/stop are
 * request flags audio__file_play_blocking()'s own loop polls, since they're
 * meant to be called from a different process while that one plays.
 * Guarded by s_audio_mutex like the rest of this file. The spawned process
 * is created with built_in=true (same as any other built-in command's own
 * process), which permission__check() always grants every permission to --
 * for now, any process can play any audio file it can already read, no
 * extra permission prompt. (app_runner__spawn_loader_process_owned() was
 * tried first, but it always creates a non-built-in process keyed by its
 * permission_key, which is right for untrusted ELF/JS loader content but
 * meant this got treated as a brand new, never-granted app and prompted
 * for storage permission on real hardware -- process_registry__create() is
 * available here because audio.c is a Core module, not a sandboxed
 * loader.) */
#define AUDIO__FILE_READ_FRAMES 512u
#define AUDIO__FILE_PLAY_TASK_STACK_BYTES 4096u

typedef struct {
    bruce_file_id_t file;
    uint16_t channels;
    uint16_t bits_per_sample; /* 8 (unsigned PCM) or 16 (signed PCM) */
    uint32_t sample_rate;
    uint32_t data_start;    /* file offset where the "data" chunk's bytes begin, for seeking */
    uint32_t data_size;     /* total bytes in the "data" chunk */
    uint32_t data_position; /* bytes into the data chunk already consumed */
} audio__wav_t;

typedef enum {
    AUDIO__FILE_FORMAT_NONE = 0,
    AUDIO__FILE_FORMAT_WAV,
    AUDIO__FILE_FORMAT_MP3,
} audio__file_format_t;

static volatile bool s_file_open;
static volatile bool s_file_playing;
static volatile bool s_file_stop_requested;
static volatile bool s_file_seek_requested;
static volatile uint32_t s_file_seek_target_ms;
static bruce_resource_id_t s_file_resource;
static audio__wav_t s_file_wav;
static audio__file_format_t s_file_format;
static esp_asp_handle_t s_mp3_handle;
/* Peak absolute sample value of the most recently decoded PCM chunk,
 * updated every time either playback loop below produces one (several
 * times a second) -- audio__file_level() below reads it for a simple
 * level-meter/reactive-visualization API. Not locked by s_audio_mutex like
 * the rest of this group: a single aligned int16_t load/store is already
 * atomic on this target, and a one-chunk-stale read is harmless for what
 * this is used for. */
static volatile int16_t s_file_level_peak;
/* MP3-only position/duration/bitrate, read by audio__file_position_ms()/
 * _duration_ms() and by audio__mp3_play_blocking() itself on a seek -- WAV
 * tracks the same information from its own header fields in s_file_wav
 * instead (sample-accurate, since raw PCM has no decoding involved). None of
 * these three exist for MP3 up front: bitrate is a running average
 * computed by audio__mp3_play_blocking()'s own loop from bytes read vs. ms
 * decoded so far (the decoder's own ESP_ASP_EVENT_TYPE_MUSIC_INFO doesn't
 * report a usable one -- see audio__mp3_event_cb()), so it reads as 0 for
 * the first fraction of a second of playback, and duration/seek derived
 * from it are *estimates* even once it settles -- there's no frame index
 * here, so a constant bitrate is assumed across the whole file, true for
 * the overwhelming majority of MP3s but not for VBR ones. Not locked by
 * s_audio_mutex, same reasoning as s_file_level_peak above. */
static volatile uint32_t s_mp3_position_ms;
static volatile uint32_t s_mp3_duration_ms;
static volatile uint32_t s_mp3_bitrate_bps;

/* Reports whether the process audio__file_play() just spawned actually
 * opened the file, for audio__file_play() itself to wait on below -- see
 * its own comment on why this is needed (in short: a caller polling
 * audio__file_is_open() right after audio__file_play() returns can't tell
 * "hasn't opened yet" apart from "already finished", and MP3's own setup
 * -- reading the whole file into RAM, building the esp_audio_simple_player
 * pipeline -- takes long enough that losing that race is the common case,
 * not an edge case). s_file_open_token identifies which audio__file_play()
 * call a given s_file_open_result belongs to, since only one play session
 * is tracked by s_file_open/s_file_format/etc. at a time but a new call can
 * be made (and get BRUCE_ERR_BUSY from audio__stream_open()) before a
 * slow-to-fail previous one has published its own result. */
static volatile uint32_t s_file_open_token;
static volatile uint32_t s_file_open_result_token;
static volatile bruce_result_t s_file_open_result;

/* True from the moment audio__file_play() spawns its background process
 * until that process either opens the file (s_file_open becomes true) or
 * fails (audio__file_publish_open_result() below). audio__file_play() itself
 * no longer waits for either -- it returns right away, matching its own
 * documented non-blocking contract -- so a caller that immediately polls
 * audio__file_is_open()/_is_playing() (ffplay's wait loop, for one) needs
 * some way to see "still opening" rather than mistaking that gap for
 * "already finished" and giving up instantly. audio__file_is_open() folds
 * this in below. */
static volatile bool s_file_opening;

/* Must NOT be called with s_audio_mutex held. */
static void audio__file_publish_open_result(uint32_t token, bruce_result_t result) {
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    s_file_open_result_token = token;
    s_file_open_result = result;
    s_file_opening = false;
    xSemaphoreGive(s_audio_mutex);
}

static bool audio__file_read_exact(bruce_file_id_t file, void *buffer, size_t size) {
    size_t got = 0;
    return storage__read(file, buffer, size, &got) == BRUCE_OK && got == size;
}

/* Opens `path` as an 8- or 16-bit PCM .wav file (mono or stereo, any sample
 * rate). Only the common cases are handled: PCM format tag (1), 8 bits/
 * sample (unsigned) or 16 bits/sample (signed). Anything else (a
 * compressed format, 24/32-bit samples, a missing or malformed header, or
 * just not a .wav at all) returns false -- this is a minimal reader, not a
 * general RIFF/WAV parser. */
static bool audio__wav_open(const char *path, audio__wav_t *out) {
    bruce_file_id_t file;
    if (storage__open(path, BRUCE_STORAGE_OPEN_READ, &file) != BRUCE_OK) return false;

    uint8_t riff_header[12];
    if (!audio__file_read_exact(file, riff_header, sizeof(riff_header)) || memcmp(riff_header, "RIFF", 4) != 0 ||
        memcmp(riff_header + 8, "WAVE", 4) != 0) {
        storage__close(file);
        return false;
    }

    bool have_fmt = false, have_data = false;
    uint16_t audio_format = 0, channels = 0, bits_per_sample = 0;
    uint32_t sample_rate = 0, data_size = 0, data_start = 0;
    while (!have_data) {
        uint8_t chunk_header[8];
        if (!audio__file_read_exact(file, chunk_header, sizeof(chunk_header))) break;
        uint32_t chunk_size = (uint32_t)chunk_header[4] | ((uint32_t)chunk_header[5] << 8) |
                               ((uint32_t)chunk_header[6] << 16) | ((uint32_t)chunk_header[7] << 24);
        if (memcmp(chunk_header, "fmt ", 4) == 0) {
            uint8_t fmt[16];
            if (chunk_size < sizeof(fmt) || !audio__file_read_exact(file, fmt, sizeof(fmt))) break;
            audio_format = (uint16_t)(fmt[0] | (fmt[1] << 8));
            channels = (uint16_t)(fmt[2] | (fmt[3] << 8));
            sample_rate =
                (uint32_t)fmt[4] | ((uint32_t)fmt[5] << 8) | ((uint32_t)fmt[6] << 16) | ((uint32_t)fmt[7] << 24);
            bits_per_sample = (uint16_t)(fmt[14] | (fmt[15] << 8));
            uint32_t skip = chunk_size - (uint32_t)sizeof(fmt);
            if (skip > 0 && storage__seek(file, (int64_t)skip, SEEK_CUR, NULL) != BRUCE_OK) break;
            have_fmt = true;
        } else if (memcmp(chunk_header, "data", 4) == 0) {
            data_size = chunk_size;
            uint64_t position = 0;
            if (storage__seek(file, 0, SEEK_CUR, &position) != BRUCE_OK) break;
            data_start = (uint32_t)position;
            have_data = true;
        } else {
            uint32_t skip = chunk_size + (chunk_size & 1u); /* chunks are word-aligned */
            if (storage__seek(file, (int64_t)skip, SEEK_CUR, NULL) != BRUCE_OK) break;
        }
    }

    if (!have_fmt || !have_data || audio_format != 1 || (bits_per_sample != 8 && bits_per_sample != 16) ||
        (channels != 1 && channels != 2) || sample_rate == 0) {
        storage__close(file);
        return false;
    }
    out->file = file;
    out->channels = channels;
    out->bits_per_sample = bits_per_sample;
    out->sample_rate = sample_rate;
    out->data_start = data_start;
    out->data_size = data_size;
    out->data_position = 0;
    return true;
}

/* Must be called with s_audio_mutex held. Format-specific teardown: a WAV
 * play owns a storage handle directly; an MP3 play owns an
 * esp_audio_simple_player instance instead (see the MP3 section below for
 * why its storage handle and RAM buffers are never held past the preload
 * step, so there's nothing format-specific to release for those here). Also
 * reached from the force-kill resource-cleanup path (audio__file_cleanup()
 * below), so esp_audio_simple_player_stop()/_destroy() briefly blocking
 * while its own task unwinds is an accepted tradeoff of integrating a
 * stateful third-party player, same as storage__close() doing real flash
 * I/O here for the WAV case. */
static void audio__file_teardown_locked(void) {
    if (s_file_format == AUDIO__FILE_FORMAT_WAV && s_file_open) {
        storage__close(s_file_wav.file);
    } else if (s_file_format == AUDIO__FILE_FORMAT_MP3 && s_mp3_handle != NULL) {
        (void)esp_audio_simple_player_stop(s_mp3_handle);
        (void)esp_audio_simple_player_destroy(s_mp3_handle);
        s_mp3_handle = NULL;
    }
    s_file_open = false;
    s_file_playing = false;
    s_file_stop_requested = false;
    s_file_seek_requested = false;
    s_file_format = AUDIO__FILE_FORMAT_NONE;
    s_file_resource = BRUCE_RESOURCE_ID_INVALID;
    s_file_level_peak = 0;
    s_mp3_position_ms = 0;
    s_mp3_duration_ms = 0;
    s_mp3_bitrate_bps = 0;
    memset(&s_file_wav, 0, sizeof(s_file_wav));
}

/* Shared by both the WAV and MP3 playback loops below, right before each
 * decoded chunk (interleaved signed 16-bit PCM, `channels` per frame) is
 * handed to audio__stream_write(). Neither loop otherwise consulted the
 * global sound setting at all -- unlike audio__tone(), which already scales
 * its synthesized samples by config__get_audio_settings()'s volume, a
 * played file went straight to the output stream at full scale regardless
 * of the configured volume or the sound-enabled toggle. Scaling in place
 * here, before the peak used for audio__file_level() is taken, makes both
 * consistent: the configured volume now actually affects file playback,
 * and a reactive UI reading the level goes flat when sound is muted or
 * turned all the way down, not just when nothing is playing. */
static void audio__file_apply_volume_and_track_level(int16_t *frames, size_t frame_count, size_t channels) {
    bool enabled = false;
    int volume = 0;
    config__get_audio_settings(&enabled, &volume);
    if (!enabled) volume = 0;
    else if (volume > 100) volume = 100;
    else if (volume < 0) volume = 0;

    /* Samples are left untouched: audio__stream_write()'s mixer applies the
     * volume once, so scaling here too would apply it twice. Only the
     * reported level is scaled. */
    size_t total_samples = frame_count * channels;
    int32_t peak = 0; /* int32_t: -INT16_MIN (32768) doesn't fit back in int16_t */
    for (size_t i = 0; i < total_samples; ++i) {
        int32_t magnitude = frames[i] < 0 ? -(int32_t)frames[i] : (int32_t)frames[i];
        if (magnitude > peak) peak = magnitude;
    }
    peak = (peak * volume * volume) / 10000; /* the mixer's curve, see audio__set_master_volume() */
    s_file_level_peak = (int16_t)(peak > INT16_MAX ? INT16_MAX : peak);
}

/* Automatic per-process cleanup -- see audio__stream_cleanup()'s identical
 * comment above on why this must stay this simple. */
static void audio__file_cleanup(void *context) {
    (void)context;
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    audio__file_teardown_locked();
    xSemaphoreGive(s_audio_mutex);
}

typedef struct {
    bool stop;
    bool playing;
    bool seek;
    uint32_t seek_ms;
} audio__file_poll_t;

/* Every s_audio_mutex critical section below is its own short
 * process_registry__operation_begin()/_end() pair rather than one spanning
 * audio__file_play()'s whole (potentially minutes-long) loop -- see
 * audio__stream_open()'s identical comment on why: force-kill waits out
 * whatever operation is in progress before deleting the task, so wrapping
 * the entire loop in one pair would make a stuck/long-playing file
 * unkillable for its whole duration, and *not* wrapping each mutex section
 * at all would risk force-kill deleting this task mid-section and leaving
 * s_audio_mutex locked forever. Returns false (nothing read) if shutdown
 * has already started. */
static bool audio__file_poll_locked(audio__file_poll_t *out) {
    if (!process_registry__operation_begin()) return false;
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    out->stop = s_file_stop_requested;
    out->playing = s_file_playing;
    out->seek = s_file_seek_requested;
    out->seek_ms = s_file_seek_target_ms;
    if (out->seek) s_file_seek_requested = false;
    xSemaphoreGive(s_audio_mutex);
    process_registry__operation_end();
    return true;
}

/* Publishes `data_position` (already advanced in audio__file_play()'s own
 * local `wav` copy) to the shared s_file_wav that
 * audio__file_position_ms()/_duration_ms() read from another process --
 * best-effort: silently skipped if shutdown has already started, same as
 * audio__file_poll_locked() above. */
static void audio__file_publish_position_locked(uint32_t data_position) {
    if (!process_registry__operation_begin()) return;
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    s_file_wav.data_position = data_position;
    xSemaphoreGive(s_audio_mutex);
    process_registry__operation_end();
}

/* Reads one sample at `bits_per_sample` from `raw` and returns it as signed
 * 16-bit PCM. 8-bit WAV samples are unsigned (128 = silence), so they're
 * recentered and scaled up; 16-bit samples are already signed and are just
 * decoded little-endian. */
static int16_t audio__wav_sample_to_pcm16(const uint8_t *raw, uint16_t bits_per_sample) {
    if (bits_per_sample == 8) return (int16_t)(((int)raw[0] - 128) * 256);
    return (int16_t)((uint16_t)raw[0] | ((uint16_t)raw[1] << 8));
}

static bruce_result_t audio__file_play_blocking(const char *path, uint32_t token) {
    audio__wav_t wav;
    if (!audio__wav_open(path, &wav)) {
        audio__file_publish_open_result(token, BRUCE_ERR_UNSUPPORTED);
        return BRUCE_ERR_UNSUPPORTED;
    }

    bruce_result_t opened = audio__stream_open(wav.channels);
    if (opened != BRUCE_OK) {
        storage__close(wav.file);
        audio__file_publish_open_result(token, opened);
        return opened;
    }

    if (!process_registry__operation_begin()) {
        (void)audio__stream_close();
        storage__close(wav.file);
        audio__file_publish_open_result(token, BRUCE_ERR_CANCELLED);
        return BRUCE_ERR_CANCELLED;
    }
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    s_file_wav = wav;
    s_file_format = AUDIO__FILE_FORMAT_WAV;
    s_file_open = true;
    s_file_playing = true;
    s_file_stop_requested = false;
    s_file_seek_requested = false;
    s_file_resource = process_registry__resource_register(audio__file_cleanup, NULL);
    s_file_open_result_token = token;
    s_file_open_result = BRUCE_OK;
    s_file_opening = false;
    xSemaphoreGive(s_audio_mutex);
    process_registry__operation_end();

    uint32_t out_rate = audio__stream_sample_rate();
    size_t sample_bytes = (size_t)wav.bits_per_sample / 8u;
    size_t frame_bytes = (size_t)wav.channels * sample_bytes;
    uint8_t *in_buf = malloc(AUDIO__FILE_READ_FRAMES * frame_bytes);
    int16_t *out_buf = malloc(AUDIO__FILE_READ_FRAMES * (size_t)wav.channels * sizeof(int16_t));
    bool out_of_memory = in_buf == NULL || out_buf == NULL;

    size_t in_count = 0, in_pos = 0;
    int16_t current_frame[2] = {0, 0};
    uint32_t acc = 0;
    bool done = out_of_memory;
    while (!done) {
        if (process__current_signal() != 0) break;

        audio__file_poll_t poll;
        if (!audio__file_poll_locked(&poll)) break; /* device shutting down */

        if (poll.stop) break;
        if (poll.seek) {
            uint64_t target_frame = ((uint64_t)poll.seek_ms * wav.sample_rate) / 1000u;
            uint64_t byte_offset = target_frame * frame_bytes;
            if (byte_offset > wav.data_size) byte_offset = wav.data_size;
            if (storage__seek(wav.file, (int64_t)(wav.data_start + byte_offset), SEEK_SET, NULL) == BRUCE_OK) {
                wav.data_position = (uint32_t)byte_offset;
                audio__file_publish_position_locked(wav.data_position);
                in_count = 0;
                in_pos = 0;
                acc = 0;
            }
        }
        if (!poll.playing) {
            s_file_level_peak = 0;
            (void)runtime__sleep(20u);
            continue;
        }

        if (in_pos >= in_count) {
            size_t want = AUDIO__FILE_READ_FRAMES * frame_bytes;
            size_t remaining = wav.data_size - wav.data_position;
            if (want > remaining) want = remaining;
            size_t got = 0;
            if (want == 0 || storage__read(wav.file, in_buf, want, &got) != BRUCE_OK || got == 0) break;
            wav.data_position += (uint32_t)got;
            audio__file_publish_position_locked(wav.data_position);
            in_count = got / frame_bytes;
            in_pos = 0;
        }

        size_t out_count = 0;
        while (in_pos < in_count && out_count < AUDIO__FILE_READ_FRAMES) {
            acc += wav.sample_rate;
            while (acc >= out_rate && in_pos < in_count) {
                acc -= out_rate;
                const uint8_t *frame = in_buf + in_pos * frame_bytes;
                current_frame[0] = audio__wav_sample_to_pcm16(frame, wav.bits_per_sample);
                if (wav.channels == 2) {
                    current_frame[1] = audio__wav_sample_to_pcm16(frame + sample_bytes, wav.bits_per_sample);
                }
                in_pos++;
            }
            out_buf[out_count * wav.channels] = current_frame[0];
            if (wav.channels == 2) out_buf[out_count * wav.channels + 1] = current_frame[1];
            out_count++;
        }

        audio__file_apply_volume_and_track_level(out_buf, out_count, wav.channels);

        size_t written = 0;
        while (written < out_count && process__current_signal() == 0) {
            size_t copied = audio__stream_write(out_buf + written * wav.channels, out_count - written);
            if (copied == 0) {
                if (runtime__sleep(10u) != BRUCE_OK) break;
                continue;
            }
            written += copied;
        }
    }

    free(in_buf);
    free(out_buf);

    bruce_resource_id_t resource = BRUCE_RESOURCE_ID_INVALID;
    if (process_registry__operation_begin()) {
        xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
        resource = s_file_resource;
        audio__file_teardown_locked();
        xSemaphoreGive(s_audio_mutex);
        process_registry__operation_end();
    }
    (void)audio__stream_close();
    if (resource != BRUCE_RESOURCE_ID_INVALID) process_registry__resource_release(resource);
    return BRUCE_OK;
}

/* A format decoded by esp_audio_simple_player: the extension it goes by in
 * the player's URI, and the /lib codec libraries carrying its decoders (MP3
 * is built in; any one present library is enough). Only MP3 and ADTS AAC
 * resync from an arbitrary byte, so other formats seek by decoding from the
 * start and dropping the audio before the target. */
#define AUDIO__CODEC_LIBS_MAX 3

typedef struct {
    const char *extension;
    const char *uri_extension;
    const char *libs[AUDIO__CODEC_LIBS_MAX];
    bool byte_seek;
} audio__codec_t;

static const audio__codec_t s_audio_codecs[] = {
    {"mp3",   "mp3",   {NULL},                                     true },
    {"aac",   "aac",   {"audio_aac"},                              true },
    {"m4a",   "m4a",   {"audio_aac", "audio_alac"},                false},
    {"mp4",   "m4a",   {"audio_aac", "audio_alac"},                false},
    {"m4b",   "m4a",   {"audio_aac", "audio_alac"},                false},
    {"ts",    "ts",    {"audio_aac"},                              false},
    {"flac",  "flac",  {"audio_flac"},                             false},
    {"ogg",   "ogg",   {"audio_vorbis", "audio_opus"},             false},
    {"oga",   "ogg",   {"audio_vorbis", "audio_opus"},             false},
    {"opus",  "ogg",   {"audio_opus"},                             false},
    {"amr",   "amr",   {"audio_amrnb"},                            false},
    {"awb",   "awb",   {"audio_amrwb"},                            false},
    {"sbc",   "sbc",   {"audio_sbc"},                              false},
    {"lc3",   "lc3",   {"audio_lc3"},                              false},
    {"g722",  "g722",  {"audio_g722"},                             false},
    {"g711a", "g711a", {"audio_g711"},                             false},
    {"g711u", "g711u", {"audio_g711"},                             false},
    /* WAVs audio__wav_open() can't read: ADPCM, A-law/mu-law, float. */
    {"wav",   "wav",   {"audio_adpcm", "audio_g711", "audio_pcm"}, false},
};

/* Context for audio__file_play_process_entry()/audio__mp3_play_process_entry()
 * below -- a heap copy of the path (the caller's own stack/path buffer
 * won't outlive this call once audio__file_play() returns) plus the open
 * token audio__file_play() generated for this call, so the blocking
 * function can publish its result under the right token (see
 * s_file_open_token's own comment above). Freed by
 * audio__file_play_process_cleanup() regardless of how the spawned process
 * ends (normal return, force-kill, or never starting at all). */
typedef struct {
    char *path; /* or an http(s) URL when `url` */
    uint32_t token;
    const audio__codec_t *codec;
    bool url;
} audio__file_play_context_t;

static int audio__file_play_process_entry(void *context) {
    audio__file_play_context_t *ctx = context;
    (void)audio__file_play_blocking(ctx->path, ctx->token);
    return 0;
}

static void audio__file_play_process_cleanup(void *context) {
    audio__file_play_context_t *ctx = context;
    /* Covers force-kill during the open window: the process never got to
     * call audio__file_publish_open_result() (or anything else) for its own
     * token, so without this s_file_opening would stay stuck true forever. */
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    if (s_file_open_result_token != ctx->token) s_file_opening = false;
    xSemaphoreGive(s_audio_mutex);
    free(ctx->path);
    free(ctx);
}

/* MP3 playback -- esp_audio_simple_player, "raw://" input scheme ---------
 *
 * esp_audio_simple_player decodes on its OWN internal FreeRTOS task, not
 * this process's, so its in/out callbacks can't call
 * storage__read()/audio__stream_write() directly: both are process-owned by
 * whichever process opened the handle/stream (see
 * storage__file_owned_by_caller_locked() in core/storage/storage.c and
 * audio__stream_write() above), and a task process_registry never created
 * resolves to BRUCE_PROCESS_ID_INVALID, so it gets rejected -- the exact
 * problem process_registry__create(built_in=true) above already solved one
 * level up for this process's own task, now one level deeper.
 *
 * Worked around by:
 *   - a small ring of still-compressed bytes (audio__mp3_source_t), filled
 *     from storage__read() by this process's own task (audio__mp3_source_fill(),
 *     called from audio__mp3_play_blocking()'s own loop below, interleaved
 *     with draining the output ring). The "in" callback just drains that
 *     ring -- a plain memcpy, no storage call, no process-identity check,
 *     safe from any task -- and waits (vTaskDelay) for more if it's
 *     temporarily empty but the file isn't finished yet. This keeps RAM use
 *     flat regardless of file size, unlike reading the whole file into RAM
 *     up front: most boards this targets have no PSRAM at all (confirmed
 *     for e.g. m5stack-cardputer/-adv, both plain ESP32-S3FN8), so even a
 *     ~700KB MP3 would never fit as one allocation on internal RAM alongside
 *     everything else already running.
 *   - the "out" callback copies decoded PCM into a small intermediate ring
 *     (its own plain FreeRTOS mutex, no process-ownership concept), which
 *     this process's own task (audio__mp3_play_blocking()'s loop) drains
 *     into audio__stream_write() the normal way.
 * Both rings come from memory__external_malloc_writable() (PSRAM when
 * available, otherwise internal RAM, never flash-backed swap -- see
 * core_sdk/memory.h), and are small/fixed-size regardless of file size.
 *
 * Position/duration/seek are not tracked for MP3 -- see audio.h. */
/* Trimmed from 2048/16384 (8KB/16KB): these boards have no PSRAM, so both
 * rings live in internal RAM (memory__external_malloc_writable() can't put
 * them anywhere else -- see its own doc comment), competing for the same
 * pool esp_audio_simple_player's pipeline needs its own one-shot internal
 * allocations from (e.g. the rate converter's ~15KB coefficients matrix,
 * opened once at playback start -- CONFIG_AUDIO_SIMPLE_PLAYER_RESAMPLE_DEST_RATE
 * in sdkconfig.defaults). Smaller rings mean less headroom against a slow
 * storage read or a backed-up I2S write before audio audibly stutters, but
 * that's a straight tradeoff against the pipeline failing to open at all. */
#define AUDIO__MP3_PCM_RING_FRAMES 1024u  /* stereo int16 frames, ~4KB */
#define AUDIO__MP3_INPUT_RING_BYTES 8192u /* compressed bytes, ~0.5s at 128kbps */
/* A network stream gets more lookahead, ~4 s at 128 kbps, to ride out Wi-Fi
 * and mobile data hiccups; playback starts once a quarter of it is in. */
#define AUDIO__URL_INPUT_RING_BYTES (64u * 1024u)
#define AUDIO__URL_PREBUFFER_BYTES (AUDIO__URL_INPUT_RING_BYTES / 4u)
#define AUDIO__URL_START_TIMEOUT_MS 15000u
#define AUDIO__URL_READ_TIMEOUT_MS 15000u
#define AUDIO__MP3_TRANSFER_FRAMES 256u
/* Mirrors sdkconfig.defaults' CONFIG_AUDIO_SIMPLE_PLAYER_RESAMPLE_DEST_RATE:
 * every MP3, whatever its own sample rate, is resampled to this rate before
 * reaching audio__mp3_out_cb(), so counting frames drained from the PCM ring
 * (below) already counts at a fixed, known rate -- used for position
 * reporting instead of tracking the source file's own sample rate. */
#define AUDIO__MP3_OUTPUT_SAMPLE_RATE 48000u

typedef struct {
    SemaphoreHandle_t lock;
    uint8_t *ring;
    size_t ring_bytes;
    size_t write_pos;
    size_t read_pos;
    size_t filled;
    bruce_file_id_t file;
    /* A network stream instead of `file`, until it ends. */
    bruce_http_job_id_t http_job;
    size_t file_size; /* SIZE_MAX for a stream, until it ends */
    size_t total_read; /* bytes pulled from `file` into the ring so far */
    /* Set (no lock needed -- see s_file_level_peak's identical reasoning)
     * right before an early user-requested stop, so audio__mp3_in_cb() can
     * bail out the same way it already does at genuine end-of-file instead
     * of retrying forever for input that audio__mp3_source_fill() has
     * stopped being called to provide -- see the stop path in
     * audio__mp3_play_blocking() for why that call stops. */
    volatile bool stop_requested;
} audio__mp3_source_t;

/* Pulls more compressed bytes from storage into the ring, up to whatever
 * free space is contiguous from the current write position (a second call
 * picks up past the wrap, same as a single-producer ring normally works).
 * Only ever called from this process's own task -- the one that actually
 * owns `file`'s storage handle -- never from esp_audio_simple_player's. */
static void audio__mp3_source_fill(audio__mp3_source_t *source) {
    if (source->total_read >= source->file_size) return;
    xSemaphoreTake(source->lock, portMAX_DELAY);
    size_t free_bytes = source->ring_bytes - source->filled;
    size_t write_pos = source->write_pos;
    xSemaphoreGive(source->lock);
    if (free_bytes == 0) return;

    size_t contiguous = source->ring_bytes - write_pos;
    size_t want = free_bytes < contiguous ? free_bytes : contiguous;
    size_t remaining_in_file = source->file_size - source->total_read;
    if (want > remaining_in_file) want = remaining_in_file;
    if (want == 0) return;

    size_t got = 0;
    if (source->http_job != BRUCE_HTTP_JOB_ID_INVALID) {
        int status = 0;
        bruce_result_t read = http__request_read(source->http_job, source->ring + write_pos, want, &got, &status);
        if (read == BRUCE_ERR_BUSY) return;
        if (read != BRUCE_OK || got == 0 || status >= 400) {
            /* Ended or failed; an error page is not audio. */
            if (read == BRUCE_OK && got > 0) http__request_cancel(source->http_job);
            source->http_job = BRUCE_HTTP_JOB_ID_INVALID;
            xSemaphoreTake(source->lock, portMAX_DELAY);
            source->file_size = source->total_read;
            xSemaphoreGive(source->lock);
            return;
        }
    } else if (storage__read(source->file, source->ring + write_pos, want, &got) != BRUCE_OK) {
        return;
    }

    xSemaphoreTake(source->lock, portMAX_DELAY);
    source->write_pos = (source->write_pos + got) % source->ring_bytes;
    source->filled += got;
    xSemaphoreGive(source->lock);
    source->total_read += got;
}

/* Runs on esp_audio_simple_player's own task. Waits (one tick, via
 * vTaskDelay -- see audio__mp3_out_cb()'s identical reasoning) for
 * audio__mp3_source_fill() to top the ring up if it's temporarily empty but
 * the file isn't fully read yet; returns less than requested (down to 0) at
 * genuine end-of-file, same as fread(). */
static int audio__mp3_in_cb(uint8_t *data, int data_size, void *ctx) {
    audio__mp3_source_t *source = ctx;
    size_t want = (size_t)data_size;
    size_t got_total = 0;
    while (got_total < want) {
        xSemaphoreTake(source->lock, portMAX_DELAY);
        size_t avail = source->filled;
        size_t chunk = want - got_total;
        if (chunk > avail) chunk = avail;
        size_t contiguous = source->ring_bytes - source->read_pos;
        size_t first = chunk < contiguous ? chunk : contiguous;
        if (first > 0) memcpy(data + got_total, source->ring + source->read_pos, first);
        if (chunk > first) memcpy(data + got_total + first, source->ring, chunk - first);
        source->read_pos = (source->read_pos + chunk) % source->ring_bytes;
        source->filled -= chunk;
        bool eof = source->total_read >= source->file_size;
        bool stop_requested = source->stop_requested;
        xSemaphoreGive(source->lock);
        got_total += chunk;
        if (chunk == 0) {
            if (eof || stop_requested) break;
            vTaskDelay(1);
        }
    }
    return (int)got_total;
}

typedef struct {
    SemaphoreHandle_t lock;
    int16_t *ring; /* stereo int16 frames, AUDIO__MP3_PCM_RING_FRAMES long */
    size_t write_pos;
    size_t read_pos;
    size_t filled;
    volatile bool finished;
} audio__mp3_pipe_t;

/* Runs on esp_audio_simple_player's own task; forced to stereo 16-bit PCM
 * by the CH_CVT/BIT_CVT sdkconfig defaults, so `data` is always int16 L/R
 * pairs. Blocks (briefly, via vTaskDelay -- not runtime__sleep(), which
 * polls this process's own kill signal, the wrong process to ask from this
 * task) when the intermediate ring is full, applying backpressure to the
 * decoder same as a blocking hardware write would. */
static int audio__mp3_out_cb(uint8_t *data, int data_size, void *ctx) {
    audio__mp3_pipe_t *pipe = ctx;
    const int16_t *samples = (const int16_t *)data;
    size_t frame_count = (size_t)data_size / (2u * sizeof(int16_t));
    size_t written = 0;
    while (written < frame_count) {
        xSemaphoreTake(pipe->lock, portMAX_DELAY);
        size_t free_frames = AUDIO__MP3_PCM_RING_FRAMES - pipe->filled;
        size_t chunk = frame_count - written;
        if (chunk > free_frames) chunk = free_frames;
        for (size_t i = 0; i < chunk; ++i) {
            pipe->ring[pipe->write_pos * 2u] = samples[(written + i) * 2u];
            pipe->ring[pipe->write_pos * 2u + 1u] = samples[(written + i) * 2u + 1u];
            pipe->write_pos = (pipe->write_pos + 1u) % AUDIO__MP3_PCM_RING_FRAMES;
        }
        pipe->filled += chunk;
        written += chunk;
        xSemaphoreGive(pipe->lock);
        /* One tick, not pdMS_TO_TICKS(5): at 100 Hz that is 0, and vTaskDelay(0)
         * only yields, so the decoder spun here and starved IDLE0 (task watchdog). */
        if (chunk == 0) vTaskDelay(1);
    }
    return data_size;
}

/* Runs on esp_audio_simple_player's own task. */
static int audio__mp3_event_cb(esp_asp_event_pkt_t *event, void *ctx) {
    audio__mp3_pipe_t *pipe = ctx;
    if (event->type == ESP_ASP_EVENT_TYPE_STATE) {
        esp_asp_state_t state = ESP_ASP_STATE_NONE;
        memcpy(&state, event->payload, event->payload_size);
        if (state == ESP_ASP_STATE_FINISHED || state == ESP_ASP_STATE_STOPPED ||
            state == ESP_ASP_STATE_ERROR) {
            pipe->finished = true;
        }
    }
    /* ESP_ASP_EVENT_TYPE_MUSIC_INFO is deliberately not handled here: traced
     * through esp_gmf_audio_dec.c, its payload's bitrate field is never
     * actually populated for MP3 decode in this version of the library (only
     * sample rate/bits/channels ever get updated) -- it always reads back
     * as 0, so it can't be used to estimate duration or a seek's byte
     * offset. audio__mp3_play_blocking()'s own loop computes a running
     * average bitrate instead, directly from bytes read vs. ms decoded so
     * far -- see s_mp3_bitrate_bps's doc comment above. */
    return 0;
}

static void audio__mp3_input_close(bruce_file_id_t file, bruce_http_job_id_t http_job) {
    if (http_job != BRUCE_HTTP_JOB_ID_INVALID) http__request_cancel(http_job);
    if (file != BRUCE_FILE_ID_INVALID) storage__close(file);
}

/* An http(s) URL streams over Core's HTTP client: Wi-Fi or mobile data,
 * redirects followed, read as it arrives, with no length limit. */
static bruce_result_t audio__mp3_open_url(const char *url, bruce_http_job_id_t *out_job) {
    static const char *const headers[] = {"User-Agent", "BruceOS/1.0", "Accept", "*/*"};
    bruce_http_request_t request = {
        .method = "GET",
        .url = url,
        .headers = headers,
        .header_count = 2,
        .timeout_ms = AUDIO__URL_READ_TIMEOUT_MS,
        .max_response_bytes = SIZE_MAX,
        .stream = true,
    };
    return http__request_start(&request, out_job);
}

static bruce_result_t
audio__mp3_play_blocking(const char *path, uint32_t token, const audio__codec_t *codec, bool url) {
    bruce_file_id_t file = BRUCE_FILE_ID_INVALID;
    bruce_http_job_id_t http_job = BRUCE_HTTP_JOB_ID_INVALID;
    uint64_t file_size = 0;
    if (url) {
        bruce_result_t started = audio__mp3_open_url(path, &http_job);
        if (started != BRUCE_OK) {
            ESP_LOGE(TAG, "mp3: could not open %s: %d", path, (int)started);
            audio__file_publish_open_result(token, started);
            return started;
        }
        file_size = SIZE_MAX;
    } else {
        if (storage__open(path, BRUCE_STORAGE_OPEN_READ, &file) != BRUCE_OK) {
            ESP_LOGE(TAG, "mp3: could not open %s", path);
            audio__file_publish_open_result(token, BRUCE_ERR_UNSUPPORTED);
            return BRUCE_ERR_UNSUPPORTED;
        }
        if (storage__seek(file, 0, SEEK_END, &file_size) != BRUCE_OK || file_size == 0 ||
            storage__seek(file, 0, SEEK_SET, NULL) != BRUCE_OK) {
            ESP_LOGE(TAG, "mp3: could not determine size of %s", path);
            audio__mp3_input_close(file, http_job);
            audio__file_publish_open_result(token, BRUCE_ERR_UNSUPPORTED);
            return BRUCE_ERR_UNSUPPORTED;
        }
    }

    size_t ring_bytes = url ? AUDIO__URL_INPUT_RING_BYTES : AUDIO__MP3_INPUT_RING_BYTES;
    const void *input_ring_buffer = memory__external_malloc_writable(ring_bytes);
    if (input_ring_buffer == NULL) {
        ESP_LOGE(TAG, "mp3: out of memory for input ring");
        audio__mp3_input_close(file, http_job);
        audio__file_publish_open_result(token, BRUCE_ERR_NO_MEMORY);
        return BRUCE_ERR_NO_MEMORY;
    }

    const void *pcm_ring_buffer =
        memory__external_malloc_writable(AUDIO__MP3_PCM_RING_FRAMES * 2u * sizeof(int16_t));
    if (pcm_ring_buffer == NULL) {
        ESP_LOGE(TAG, "mp3: out of memory for PCM ring");
        (void)memory__external_free(input_ring_buffer);
        audio__mp3_input_close(file, http_job);
        audio__file_publish_open_result(token, BRUCE_ERR_NO_MEMORY);
        return BRUCE_ERR_NO_MEMORY;
    }

    bruce_result_t opened = audio__stream_open(2);
    if (opened != BRUCE_OK) {
        ESP_LOGE(TAG, "mp3: audio__stream_open() failed: %d", (int)opened);
        (void)memory__external_free(pcm_ring_buffer);
        (void)memory__external_free(input_ring_buffer);
        audio__mp3_input_close(file, http_job);
        audio__file_publish_open_result(token, opened);
        return opened;
    }

    audio__mp3_source_t source = {0};
    source.lock = xSemaphoreCreateMutex();
    source.ring = (uint8_t *)input_ring_buffer;
    source.ring_bytes = ring_bytes;
    source.file = file;
    source.http_job = http_job;
    source.file_size = url ? SIZE_MAX : (size_t)file_size;

    audio__mp3_pipe_t pipe = {0};
    pipe.lock = xSemaphoreCreateMutex();
    pipe.ring = (int16_t *)pcm_ring_buffer;
    if (source.lock == NULL || pipe.lock == NULL) {
        ESP_LOGE(TAG, "mp3: out of memory for ring locks");
        if (source.lock != NULL) vSemaphoreDelete(source.lock);
        if (pipe.lock != NULL) vSemaphoreDelete(pipe.lock);
        (void)audio__stream_close();
        (void)memory__external_free(pcm_ring_buffer);
        (void)memory__external_free(input_ring_buffer);
        audio__mp3_input_close(file, source.http_job);
        audio__file_publish_open_result(token, BRUCE_ERR_NO_MEMORY);
        return BRUCE_ERR_NO_MEMORY;
    }

    int16_t transfer[AUDIO__MP3_TRANSFER_FRAMES * 2u];
    /* Everything below runs once per esp_audio_simple_player session. A
     * fresh session is created from scratch -- the library exposes no seek
     * API -- for the initial play and again for every seek, each starting
     * the decoder at a (re-primed) byte offset into the same still-open
     * file; `start_byte_offset`/`position_base_ms` carry the target across
     * iterations. A session that reaches a natural end (nothing left to
     * seek to) just breaks out below instead of looping again. */
    size_t start_byte_offset = 0;
    uint32_t position_base_ms = 0;
    /* Formats without byte seek restart from the start; audio before this is dropped. */
    uint32_t skip_until_ms = 0;
    bool first_session = true;
    char uri[32];
    snprintf(uri, sizeof(uri), "raw://local/audio.%s", codec->uri_extension);

    for (;;) {
        if (!url && storage__seek(file, (int64_t)start_byte_offset, SEEK_SET, NULL) != BRUCE_OK) break;
        source.write_pos = 0;
        source.read_pos = 0;
        source.filled = 0;
        source.total_read = start_byte_offset;
        source.stop_requested = false;
        pipe.write_pos = 0;
        pipe.read_pos = 0;
        pipe.filled = 0;
        pipe.finished = false;

        /* Prime the input ring before the decoder's first pull so it doesn't
         * immediately starve waiting on this process's own (much slower,
         * polling) main loop below. */
        if (url) {
            /* Wait for some of the stream, so playback doesn't stutter at once. */
            uint64_t deadline = runtime__now() + AUDIO__URL_START_TIMEOUT_MS;
            while (source.filled < AUDIO__URL_PREBUFFER_BYTES && source.total_read < source.file_size &&
                   runtime__now() < deadline && process__current_signal() == 0) {
                size_t filled_before = source.filled;
                audio__mp3_source_fill(&source);
                if (source.filled == filled_before) (void)runtime__sleep(20u);
            }
        }
        while (source.filled < ring_bytes && source.total_read < source.file_size) {
            size_t filled_before = source.filled;
            audio__mp3_source_fill(&source);
            if (source.filled == filled_before) break; /* a read failed; let the decoder discover EOF */
        }
        if (url && source.filled == 0) {
            ESP_LOGE(TAG, "mp3: no audio from %s", path);
            vSemaphoreDelete(source.lock);
            vSemaphoreDelete(pipe.lock);
            (void)audio__stream_close();
            (void)memory__external_free(pcm_ring_buffer);
            (void)memory__external_free(input_ring_buffer);
            audio__mp3_input_close(file, source.http_job);
            audio__file_publish_open_result(token, BRUCE_ERR_IO);
            return BRUCE_ERR_IO;
        }

        esp_asp_cfg_t cfg = {
            .in = {.cb = audio__mp3_in_cb, .user_ctx = &source},
            .out = {.cb = audio__mp3_out_cb, .user_ctx = &pipe},
            .task_prio = (int)AUDIO__MP3_DECODE_TASK_PRIORITY,
            .task_stack = 6 * 1024,
            .task_stack_in_ext = esp_gmf_oal_mem_spiram_stack_is_enabled(),
        };
        esp_asp_handle_t handle = NULL;
        esp_gmf_err_t new_result = esp_audio_simple_player_new(&cfg, &handle);
        if (new_result != ESP_GMF_ERR_OK || handle == NULL) {
            ESP_LOGE(TAG, "mp3: esp_audio_simple_player_new() failed: %d", (int)new_result);
            if (!first_session) break; /* a seek-restart failing just ends playback, like any other mid-track error */
            vSemaphoreDelete(source.lock);
            vSemaphoreDelete(pipe.lock);
            (void)audio__stream_close();
            (void)memory__external_free(pcm_ring_buffer);
            (void)memory__external_free(input_ring_buffer);
            audio__mp3_input_close(file, source.http_job);
            audio__file_publish_open_result(token, BRUCE_ERR_NO_MEMORY);
            return BRUCE_ERR_NO_MEMORY;
        }
        (void)esp_audio_simple_player_set_event(handle, audio__mp3_event_cb, &pipe);

        if (first_session) {
            if (!process_registry__operation_begin()) {
                (void)esp_audio_simple_player_destroy(handle);
                vSemaphoreDelete(source.lock);
                vSemaphoreDelete(pipe.lock);
                (void)audio__stream_close();
                (void)memory__external_free(pcm_ring_buffer);
                (void)memory__external_free(input_ring_buffer);
                audio__mp3_input_close(file, source.http_job);
                audio__file_publish_open_result(token, BRUCE_ERR_CANCELLED);
                return BRUCE_ERR_CANCELLED;
            }
            audio__ensure_mutex();
            xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
            s_file_format = AUDIO__FILE_FORMAT_MP3;
            s_mp3_handle = handle;
            s_file_open = true;
            s_file_playing = true;
            s_file_stop_requested = false;
            s_file_seek_requested = false;
            s_file_resource = process_registry__resource_register(audio__file_cleanup, NULL);
            s_file_open_result_token = token;
            s_file_open_result = BRUCE_OK;
            s_file_opening = false;
            xSemaphoreGive(s_audio_mutex);
            process_registry__operation_end();
        } else if (process_registry__operation_begin()) {
            xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
            s_mp3_handle = handle;
            xSemaphoreGive(s_audio_mutex);
            process_registry__operation_end();
        }

        /* The pipeline's own elements (decoder, resampler, ...) open -- and do
         * their own one-shot internal allocations, e.g. the resampler's
         * coefficients matrix -- asynchronously on esp_audio_simple_player's own
         * task after this call, not synchronously inside it, so a failure there
         * (logged by esp_ae/esp_gmf itself, then delivered to
         * audio__mp3_event_cb() as ESP_GMF_EVENT_STATE_ERROR) can't be caught by
         * checking run_result alone. Logged here so a failure a few lines later
         * in the serial log has the actual free-heap number next to it instead
         * of requiring another guess at how much headroom the pipeline needed. */
        ESP_LOGI(TAG, "mp3: free heap before run(): %u bytes", (unsigned)esp_get_free_heap_size());
        esp_gmf_err_t run_result = esp_audio_simple_player_run(handle, uri, NULL);
        if (run_result != ESP_GMF_ERR_OK) {
            ESP_LOGE(TAG, "mp3: esp_audio_simple_player_run() failed: %d", (int)run_result);
            pipe.finished = true;
        } else {
            ESP_LOGI(TAG, "mp3: playing %s (%u bytes) from offset %u", path, (unsigned)source.file_size,
                     (unsigned)start_byte_offset);
        }

        bool want_restart = false;
        uint32_t restart_target_ms = 0;
        uint32_t played_frames_this_session = 0;

        for (;;) {
            if (process__current_signal() != 0) goto done;
            audio__file_poll_t poll;
            if (!audio__file_poll_locked(&poll)) goto done; /* device shutting down */
            if (poll.stop) {
                /* esp_audio_simple_player_stop() is a synchronous call: it waits
                 * for the decoder's own task to notice a stop request, which it
                 * only ever checks *between* whole process cycles (one call
                 * through decode -> bit-convert -> resample -> out_cb). Calling
                 * it from this task deadlocks against that task, the same way
                 * esp_audio_simple_player_pause() did (removed above) -- and
                 * draining/pre-feeding the rings just once before the call (two
                 * earlier attempts at this) is still racy: the decoder task runs
                 * its own loop independently and can start another cycle, and
                 * get stuck on either ring again, in the gap between our last
                 * drain and the stop() call actually blocking on it.
                 *
                 * So never call stop() from here at all. Instead, flag the input
                 * side to report EOF immediately (same as audio__mp3_in_cb()
                 * already does at genuine end of file) and fall through to the
                 * ordinary pump logic below, same as every other iteration --
                 * exactly like a natural end-of-track exit, which has never
                 * deadlocked, because the decoder reaches ESP_ASP_STATE_FINISHED
                 * (audio__mp3_event_cb() -> pipe.finished) on its own and this
                 * loop's own `finished` check below breaks out once it does. The
                 * now-redundant esp_audio_simple_player_stop() call still happens
                 * once, safely, in audio__file_teardown_locked() after this loop
                 * exits -- by then the decoder task has already reached a
                 * terminal state, so that call returns immediately instead of
                 * waiting on anything. */
                source.stop_requested = true;
            }
            /* A live stream can't seek; the request is just dropped. */
            if (poll.seek && !want_restart && !url) {
                /* Same reasoning as the stop case above: never call any
                 * esp_audio_simple_player_*() control API from here.
                 * Flagging early EOF drains this session down to a clean
                 * ESP_ASP_STATE_FINISHED the same way a stop does, and once
                 * `finished` is observed below, a brand new session starts
                 * at the seeked-to byte offset instead of tearing this whole
                 * function down. */
                want_restart = true;
                restart_target_ms = poll.seek_ms;
                source.stop_requested = true;
            }
            if (!poll.playing && !source.stop_requested) {
                /* Deliberately never calls esp_audio_simple_player_pause() here:
                 * that was tried and deadlocks the decoder's own task against
                 * this very loop -- pause() blocks this task waiting for the
                 * decoder to acknowledge, but the decoder can't acknowledge
                 * because it's blocked inside its output callback waiting for
                 * ring space that only this (now-blocked) loop could free.
                 * Simply not draining the ring here is safe instead: once it
                 * fills (AUDIO__MP3_PCM_RING_FRAMES), the decoder's own output
                 * callback already retries/backs off on its own (the same
                 * mechanism that already handles the ring being momentarily
                 * full during ordinary playback) -- nothing is lost, and
                 * resuming (just draining again below) picks up right where
                 * decoding left off. */
                s_file_level_peak = 0;
                (void)runtime__sleep(10u);
                continue;
            }

            if (!source.stop_requested) audio__mp3_source_fill(&source);

            xSemaphoreTake(pipe.lock, portMAX_DELAY);
            size_t want = pipe.filled < AUDIO__MP3_TRANSFER_FRAMES ? pipe.filled : AUDIO__MP3_TRANSFER_FRAMES;
            for (size_t i = 0; i < want; ++i) {
                transfer[i * 2u] = pipe.ring[pipe.read_pos * 2u];
                transfer[i * 2u + 1u] = pipe.ring[pipe.read_pos * 2u + 1u];
                pipe.read_pos = (pipe.read_pos + 1u) % AUDIO__MP3_PCM_RING_FRAMES;
            }
            pipe.filled -= want;
            bool finished = pipe.finished && pipe.filled == 0;
            xSemaphoreGive(pipe.lock);

            if (want > 0) {
                played_frames_this_session += (uint32_t)want;
                s_mp3_position_ms = position_base_ms + (uint32_t)(((uint64_t)played_frames_this_session * 1000u) /
                                                                   AUDIO__MP3_OUTPUT_SAMPLE_RATE);
                if (s_mp3_position_ms < skip_until_ms) continue;
                audio__file_apply_volume_and_track_level(transfer, want, 2);
                /* Gated on >300ms decoded so the ratio has settled past the
                 * input ring's own priming (otherwise the first update or
                 * two, with very little decoded time in the denominator,
                 * reads as a wildly too-high bitrate / too-low duration for
                 * a brief moment). Recomputed every chunk after that so a
                 * VBR file's average keeps refining as more of it decodes,
                 * rather than freezing at an early guess. */
                if (s_mp3_position_ms > 300u) {
                    s_mp3_bitrate_bps = (uint32_t)(((uint64_t)source.total_read * 8000u) / s_mp3_position_ms);
                    s_mp3_duration_ms = !url && s_mp3_bitrate_bps > 0
                                            ? (uint32_t)(((uint64_t)source.file_size * 8000u) / s_mp3_bitrate_bps)
                                            : 0;
                }

                size_t written = 0;
                while (written < want && process__current_signal() == 0) {
                    size_t copied = audio__stream_write(transfer + written * 2u, want - written);
                    if (copied == 0) {
                        if (runtime__sleep(10u) != BRUCE_OK) break;
                        continue;
                    }
                    written += copied;
                }
            } else if (finished) {
                break;
            } else {
                (void)runtime__sleep(10u);
            }
        }

        /* `finished` above only goes true once the decoder task has reached
         * a terminal state (FINISHED/STOPPED/ERROR), and (confirmed by
         * reading esp_gmf_task.c itself) that only happens after its own
         * close-job cleanup loop has already completed -- so destroying it
         * here is always safe, never a wait on anything. Nulling the shared
         * handle first (same lock/registry pattern as publishing it above)
         * keeps audio__file_teardown_locked()'s own stop()+destroy() from
         * ever running on a handle this function already destroyed. */
        if (process_registry__operation_begin()) {
            xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
            s_mp3_handle = NULL;
            xSemaphoreGive(s_audio_mutex);
            process_registry__operation_end();
        }
        (void)esp_audio_simple_player_destroy(handle);

        if (!want_restart) break;

        /* Approximate: there's no frame index here to look up an exact byte
         * offset for a timestamp, so this assumes a constant bitrate across
         * the whole file (true for the overwhelming majority of MP3s, off
         * by some amount for VBR ones) using s_mp3_bitrate_bps, the running
         * average this loop computes above. The decoder is relied on to
         * resync to the next valid frame on its own from whatever byte this
         * lands on mid-frame -- standard behaviour for this class of
         * decoder, and exactly what a seek on a real MP3 player does
         * without a precomputed frame index either. If the bitrate isn't
         * known yet (seeking in the first ~300ms after opening, before the
         * estimate above has settled), the seek is dropped rather than
         * guessing -- resuming from roughly where this session left off
         * (source.total_read, slightly ahead of what's actually been
         * decoded by the input ring's own lookahead -- same order of
         * imprecision already accepted above) instead of restarting from
         * this session's original start offset and losing progress. */
        if (!codec->byte_seek) {
            start_byte_offset = 0;
            position_base_ms = 0;
            skip_until_ms = restart_target_ms;
            first_session = false;
            continue;
        }
        if (s_mp3_bitrate_bps == 0) {
            start_byte_offset = source.total_read;
            position_base_ms = s_mp3_position_ms;
            first_session = false;
            continue;
        }
        uint64_t target_offset = ((uint64_t)restart_target_ms * s_mp3_bitrate_bps) / 8000u;
        start_byte_offset = target_offset >= source.file_size ? source.file_size : (size_t)target_offset;
        position_base_ms = restart_target_ms;
        first_session = false;
    }

done:
    vSemaphoreDelete(source.lock);
    vSemaphoreDelete(pipe.lock);
    (void)memory__external_free(pcm_ring_buffer);
    (void)memory__external_free(input_ring_buffer);
    audio__mp3_input_close(file, source.http_job);

    bruce_resource_id_t resource = BRUCE_RESOURCE_ID_INVALID;
    if (process_registry__operation_begin()) {
        xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
        resource = s_file_resource;
        audio__file_teardown_locked();
        xSemaphoreGive(s_audio_mutex);
        process_registry__operation_end();
    }
    (void)audio__stream_close();
    if (resource != BRUCE_RESOURCE_ID_INVALID) process_registry__resource_release(resource);
    return BRUCE_OK;
}

typedef struct {
    lib_handle_t *libs[AUDIO__CODEC_LIBS_MAX];
    const audio_codec_lib_t *apis[AUDIO__CODEC_LIBS_MAX];
} audio__codec_libs_t;

/* Loads the codec's /lib libraries and registers their decoders. The
 * libraries share esp_audio_codec's structs, so one built from another
 * version is refused. */
static bruce_result_t audio__codec_libs_load(const audio__codec_t *codec, audio__codec_libs_t *out) {
    memset(out, 0, sizeof(*out));
    if (codec->libs[0] == NULL) return BRUCE_OK;
    bool any = false;
    for (size_t i = 0; i < AUDIO__CODEC_LIBS_MAX && codec->libs[i] != NULL; ++i) {
        lib_handle_t *lib = NULL;
        const void *api = NULL;
        if (lib__open(codec->libs[i], &lib, &api) != BRUCE_OK) continue;
        const audio_codec_lib_t *codec_lib = api;
        if (codec_lib->abi != AUDIO_CODEC_LIB_ABI ||
            codec_lib->decoder_count > AUDIO_CODEC_LIB_DECODERS_MAX ||
            strcmp(codec_lib->codec_version(), esp_audio_codec_get_version()) != 0) {
            ESP_LOGE(TAG, "codec library %s does not match this firmware", codec->libs[i]);
            lib__close(lib);
            continue;
        }
        for (size_t d = 0; d < codec_lib->decoder_count; ++d) {
            esp_audio_dec_unregister(codec_lib->decoders[d].type);
            (void)esp_audio_dec_register(codec_lib->decoders[d].type, &codec_lib->decoders[d].ops);
        }
        out->libs[i] = lib;
        out->apis[i] = codec_lib;
        any = true;
    }
    return any ? BRUCE_OK : BRUCE_ERR_UNSUPPORTED;
}

static void audio__codec_libs_unload(audio__codec_libs_t *libs) {
    for (size_t i = 0; i < AUDIO__CODEC_LIBS_MAX; ++i) {
        if (libs->libs[i] == NULL) continue;
        for (size_t d = 0; d < libs->apis[i]->decoder_count; ++d) {
            esp_audio_dec_unregister(libs->apis[i]->decoders[d].type);
        }
        lib__close(libs->libs[i]);
    }
}

static int audio__mp3_play_process_entry(void *context) {
    audio__file_play_context_t *ctx = context;
    audio__codec_libs_t libs;
    bruce_result_t loaded = audio__codec_libs_load(ctx->codec, &libs);
    if (loaded != BRUCE_OK) {
        audio__file_publish_open_result(ctx->token, loaded);
        return 0;
    }
    (void)audio__mp3_play_blocking(ctx->path, ctx->token, ctx->codec, ctx->url);
    audio__codec_libs_unload(&libs);
    return 0;
}

static const audio__codec_t *audio__codec_for_path(const char *path) {
    const char *dot = strrchr(path, '.');
    if (dot == NULL || strchr(dot, '/') != NULL) return NULL;
    for (size_t i = 0; i < sizeof(s_audio_codecs) / sizeof(s_audio_codecs[0]); ++i) {
        if (strcasecmp(dot + 1, s_audio_codecs[i].extension) == 0) return &s_audio_codecs[i];
    }
    return NULL;
}

/* Whether this build can decode the codec: built in, or a library present. */
static bool audio__codec_available(const audio__codec_t *codec) {
    if (codec->libs[0] == NULL) return true;
    for (size_t i = 0; i < AUDIO__CODEC_LIBS_MAX && codec->libs[i] != NULL; ++i) {
        if (lib__exists(codec->libs[i])) return true;
    }
    return false;
}

bool audio__file_supported(const char *path) {
    if (path == NULL) return false;
    const char *dot = strrchr(path, '.');
    if (dot != NULL && strcasecmp(dot, ".wav") == 0) return true;
    const audio__codec_t *codec = audio__codec_for_path(path);
    return codec != NULL && audio__codec_available(codec);
}

/* Starts the player process for a file or URL; see audio__file_play(). */
static bruce_result_t
audio__file_spawn(const char *path, size_t path_length, const audio__codec_t *codec, bool is_wav, bool url) {
    audio__file_play_context_t *context = malloc(sizeof(*context));
    if (context == NULL) return BRUCE_ERR_NO_MEMORY;
    context->path = malloc(path_length + 1);
    if (context->path == NULL) {
        free(context);
        return BRUCE_ERR_NO_MEMORY;
    }
    memcpy(context->path, path, path_length + 1);
    context->codec = codec;
    context->url = url;

    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    uint32_t token = ++s_file_open_token;
    /* Set before the process is even spawned, so there's no gap in which a
     * caller that polls audio__file_is_open() immediately after this
     * function returns (ffplay's wait loop, for one) could see "not open"
     * and mistake "hasn't opened yet" for "already finished" -- see
     * s_file_opening's own comment above. Cleared once the spawned process
     * actually opens or fails (audio__file_publish_open_result(), the two
     * success paths, or, if it's force-killed before either, the process's
     * own cleanup callback). */
    s_file_opening = true;
    xSemaphoreGive(s_audio_mutex);
    context->token = token;

    process_create_params_t params = {
        .name = "audio.file",
        .built_in = true,
        .start_in_background = true,
        .stack_bytes = AUDIO__FILE_PLAY_TASK_STACK_BYTES,
        .priority = AUDIO__PRODUCER_TASK_PRIORITY,
        .process_entry = is_wav ? audio__file_play_process_entry : audio__mp3_play_process_entry,
        .process_entry_context = context,
        .process_entry_cleanup = audio__file_play_process_cleanup,
    };
    bruce_process_id_t spawned_id = BRUCE_PROCESS_ID_INVALID;
    bruce_result_t created = process_registry__create(&params, &spawned_id);
    if (created != BRUCE_OK) {
        xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
        s_file_opening = false;
        xSemaphoreGive(s_audio_mutex);
        free(context->path);
        free(context);
        return created;
    }
    return BRUCE_OK;
}

bruce_result_t audio__file_play(const char *path) {
    if (path == NULL || path[0] == '\0') return BRUCE_ERR_INVALID_ARGUMENT;
    size_t path_length = strlen(path);
    if (path_length >= BRUCE_STORAGE_PATH_MAX) return BRUCE_ERR_INVALID_ARGUMENT;

    /* Quick synchronous validation so a bad path/format is reported to the
     * caller immediately instead of silently failing in the background --
     * closed right away because the spawned process below reopens the file
     * itself (a storage handle can't cross processes). Cheap: this only
     * reads the WAV header or probes the MP3's existence/size, never the
     * full audio data. */
    audio__wav_t probe;
    bool is_wav = audio__wav_open(path, &probe);
    if (is_wav) storage__close(probe.file);
    const audio__codec_t *codec = is_wav ? NULL : audio__codec_for_path(path);
    bool decodable = false;
    if (codec != NULL && audio__codec_available(codec)) {
        bruce_file_id_t probe_file;
        if (storage__open(path, BRUCE_STORAGE_OPEN_READ, &probe_file) == BRUCE_OK) {
            uint64_t size = 0;
            decodable = storage__seek(probe_file, 0, SEEK_END, &size) == BRUCE_OK && size > 0;
            storage__close(probe_file);
        }
    }
    if (!is_wav && !decodable) return BRUCE_ERR_UNSUPPORTED;

    return audio__file_spawn(path, path_length, codec, is_wav, false);
}

/* The codec named by `format` ("mp3", "aac", ...), else by the URL's file
 * extension, else MP3, the most common stream format. */
static const audio__codec_t *audio__codec_for_url(const char *url, const char *format) {
    char name[24];
    if (format != NULL && format[0] != '\0') {
        snprintf(name, sizeof(name), "x.%s", format);
        return audio__codec_for_path(name);
    }
    const char *start = strstr(url, "://");
    start = start != NULL ? start + 3 : url;
    size_t length = strcspn(start, "?#");
    char path[BRUCE_STORAGE_PATH_MAX];
    snprintf(path, sizeof(path), "%.*s", (int)(length < sizeof(path) ? length : sizeof(path) - 1), start);
    const audio__codec_t *codec = strchr(path, '/') != NULL ? audio__codec_for_path(strrchr(path, '/')) : NULL;
    return codec != NULL ? codec : &s_audio_codecs[0];
}

bruce_result_t audio__url_play(const char *url, const char *format) {
    if (url == NULL || (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0)) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    size_t url_length = strlen(url);
    if (url_length >= BRUCE_AUDIO_URL_MAX) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_HTTP);
    if (permission != BRUCE_OK) return permission;
    const audio__codec_t *codec = audio__codec_for_url(url, format);
    if (codec == NULL || !audio__codec_available(codec)) return BRUCE_ERR_UNSUPPORTED;
    return audio__file_spawn(url, url_length, codec, false, true);
}

bruce_result_t audio__file_pause(void) {
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    bruce_result_t result = s_file_open ? BRUCE_OK : BRUCE_ERR_INVALID_STATE;
    if (result == BRUCE_OK) s_file_playing = false;
    xSemaphoreGive(s_audio_mutex);
    return result;
}

bruce_result_t audio__file_resume(void) {
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    bruce_result_t result = s_file_open ? BRUCE_OK : BRUCE_ERR_INVALID_STATE;
    if (result == BRUCE_OK) s_file_playing = true;
    xSemaphoreGive(s_audio_mutex);
    return result;
}

bruce_result_t audio__file_seek(uint32_t position_ms) {
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    bruce_result_t result = s_file_open ? BRUCE_OK : BRUCE_ERR_INVALID_STATE;
    if (result == BRUCE_OK) {
        s_file_seek_target_ms = position_ms;
        s_file_seek_requested = true;
    }
    xSemaphoreGive(s_audio_mutex);
    return result;
}

bruce_result_t audio__file_stop(void) {
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    bruce_result_t result = s_file_open ? BRUCE_OK : BRUCE_ERR_INVALID_STATE;
    if (result == BRUCE_OK) s_file_stop_requested = true;
    xSemaphoreGive(s_audio_mutex);
    return result;
}

bool audio__file_is_open(void) {
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    bool open = s_file_open || s_file_opening;
    xSemaphoreGive(s_audio_mutex);
    return open;
}

bool audio__file_is_playing(void) {
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    bool playing = s_file_open && s_file_playing;
    xSemaphoreGive(s_audio_mutex);
    return playing;
}

uint8_t audio__file_level(void) {
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    int16_t peak = s_file_open && s_file_playing ? s_file_level_peak : 0;
    xSemaphoreGive(s_audio_mutex);
    return (uint8_t)(((int32_t)peak * 100) / INT16_MAX);
}

uint32_t audio__file_position_ms(void) {
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    uint32_t ms = 0;
    if (s_file_open && s_file_format == AUDIO__FILE_FORMAT_MP3) {
        ms = s_mp3_position_ms;
    } else if (s_file_open && s_file_wav.sample_rate > 0) {
        uint32_t frame_bytes = (uint32_t)s_file_wav.channels * ((uint32_t)s_file_wav.bits_per_sample / 8u);
        uint32_t frames = s_file_wav.data_position / frame_bytes;
        ms = (uint32_t)(((uint64_t)frames * 1000u) / s_file_wav.sample_rate);
    }
    xSemaphoreGive(s_audio_mutex);
    return ms;
}

uint32_t audio__file_duration_ms(void) {
    audio__ensure_mutex();
    xSemaphoreTake(s_audio_mutex, portMAX_DELAY);
    uint32_t ms = 0;
    if (s_file_open && s_file_format == AUDIO__FILE_FORMAT_MP3) {
        ms = s_mp3_duration_ms;
    } else if (s_file_open && s_file_wav.sample_rate > 0) {
        uint32_t frame_bytes = (uint32_t)s_file_wav.channels * ((uint32_t)s_file_wav.bits_per_sample / 8u);
        uint32_t frames = s_file_wav.data_size / frame_bytes;
        ms = (uint32_t)(((uint64_t)frames * 1000u) / s_file_wav.sample_rate);
    }
    xSemaphoreGive(s_audio_mutex);
    return ms;
}

#define AUDIO__IDLE_STOP_MS 3000

/* Only where the chip light-sleeps by itself; elsewhere the clocks keep
 * running as before. i2s_channel_disable() keeps the pins driven, so the
 * amplifier doesn't hiss as it did on released (floating) pins. */
void audio__power_idle(void) {
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE && CONFIG_BRUCE_AUDIO_BACKEND_I2S && !CONFIG_BRUCE_QEMU_TEST_MODE
    if (!s_i2s_tx_ready || s_i2s_tx_stopped || runtime__now() - s_i2s_used_at < AUDIO__IDLE_STOP_MS) return;
    audio__ensure_mutex();
    if (xSemaphoreTake(s_audio_mutex, 0) != pdTRUE) return;
    bool busy = atomic_load(&s_tone_frames) != 0;
    for (uint32_t i = 0; i < AUDIO__STREAM_SLOTS && !busy; ++i) busy = atomic_load(&s_slots[i].active);
    if (busy) {
        s_i2s_used_at = runtime__now();
    } else if (i2s_channel_disable(s_i2s_tx_channel) == ESP_OK) {
        s_i2s_tx_stopped = true;
    }
    xSemaphoreGive(s_audio_mutex);
#endif
}
