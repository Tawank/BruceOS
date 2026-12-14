#include "hal/hal_audio.h"

#include <stdatomic.h>
#include "esp_attr.h"

#include "sdkconfig.h"

#if CONFIG_SOC_USB_OTG_SUPPORTED && !CONFIG_BRUCE_QEMU_TEST_MODE
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "usb/uac_host.h"
#include "usb/usb_helpers.h"

#define HAL_AUDIO_USB_READ_FRAMES 120u

/* One open interface: what plays or what records. */
typedef struct {
    uac_host_device_handle_t device;
    _Atomic(uac_host_device_handle_t) disconnected;
    atomic_uint id; /* 0: not running. */
    uint32_t rate;
    uint8_t channels;
} hal_audio_usb_stream_t;

static portMUX_TYPE s_devices_lock = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t s_mutex_storage;
static SemaphoreHandle_t s_mutex;
static hal_audio_usb_info_t s_devices[HAL_AUDIO_USB_LIMIT];
static uint32_t s_next_id = HAL_AUDIO_USB_ID_FIRST;
static atomic_bool s_stopping;
static atomic_bool s_running;
static hal_audio_usb_stream_t s_output;
static hal_audio_usb_stream_t s_input;
static hal_audio_render_t s_render;
static hal_audio_capture_t s_capture;
static uint32_t s_resample_phase; /* Q15 position between the last two recorded frames. */
static int32_t s_resample_last;

static void hal_audio_usb_add(uint8_t address, uint8_t interface, bool input) {
    portENTER_CRITICAL(&s_devices_lock);
    hal_audio_usb_info_t *slot = NULL;
    for (size_t i = 0; i < HAL_AUDIO_USB_LIMIT; ++i) {
        hal_audio_usb_info_t *entry = &s_devices[i];
        if (entry->id != 0 && entry->address == address && entry->interface == interface) {
            slot = NULL;
            break;
        }
        if (slot == NULL && entry->id == 0) slot = entry;
    }
    if (slot != NULL) {
        *slot = (hal_audio_usb_info_t){
            .id = s_next_id++, .address = address, .interface = interface, .input = input,
        };
    }
    portEXIT_CRITICAL(&s_devices_lock);
}

void hal_audio_usb_discover(uint8_t address, const usb_config_desc_t *config) {
    int offset = 0;
    const usb_standard_desc_t *descriptor = (const usb_standard_desc_t *)config;
    while ((descriptor = usb_parse_next_descriptor_of_type(descriptor, config->wTotalLength,
                                                           USB_B_DESCRIPTOR_TYPE_INTERFACE, &offset)) != NULL) {
        const usb_intf_desc_t *interface = (const usb_intf_desc_t *)descriptor;
        if (interface->bInterfaceClass != 1 || interface->bInterfaceSubClass != 2 ||
            interface->bAlternateSetting == 0) continue;
        bool in = false, out = false;
        for (int i = 0; i < interface->bNumEndpoints; ++i) {
            int endpoint_offset = offset;
            const usb_ep_desc_t *endpoint = usb_parse_endpoint_descriptor_by_index(
                interface, i, config->wTotalLength, &endpoint_offset);
            if (endpoint == NULL || (endpoint->bmAttributes & 3) != 1) continue;
            if (endpoint->bEndpointAddress & 0x80) in = true;
            else out = true;
        }
        /* An output's IN endpoint only reports its clock. */
        if (in || out) hal_audio_usb_add(address, interface->bInterfaceNumber, !out);
    }
}

static void hal_audio_usb_driver_event(uint8_t address, uint8_t interface, uac_host_driver_event_t event, void *arg) {
    (void)address;
    (void)interface;
    (void)event;
    (void)arg;
}

void hal_audio_usb_removed(uint8_t address) {
    portENTER_CRITICAL(&s_devices_lock);
    for (size_t i = 0; i < HAL_AUDIO_USB_LIMIT; ++i) {
        if (s_devices[i].address == address) s_devices[i] = (hal_audio_usb_info_t){0};
    }
    portEXIT_CRITICAL(&s_devices_lock);
}

static void hal_audio_usb_event(uac_host_device_handle_t device, uac_host_device_event_t event, void *arg) {
    hal_audio_usb_stream_t *stream = arg;
    if (event == UAC_HOST_DRIVER_EVENT_DISCONNECTED) atomic_store(&stream->disconnected, device);
}

static esp_err_t hal_audio_usb_close(hal_audio_usb_stream_t *stream) {
    atomic_store(&stream->id, 0);
    if (stream->device == NULL) return ESP_OK;
    esp_err_t err = uac_host_device_close(stream->device);
    if (err == ESP_OK) {
        uac_host_device_handle_t closed = stream->device;
        atomic_compare_exchange_strong(&stream->disconnected, &closed, NULL);
        stream->device = NULL;
    }
    return err;
}

/* Hands what the microphone sent to the capture callback, at our rate. */
static void hal_audio_usb_record(void) {
    int16_t in[HAL_AUDIO_USB_READ_FRAMES * 2u], out[HAL_AUDIO_USB_READ_FRAMES];
    size_t frame_bytes = s_input.channels * sizeof(*in), out_count = 0;
    uint32_t wanted = HAL_AUDIO_USB_READ_FRAMES * frame_bytes, bytes = wanted;
    uint32_t step = (s_input.rate << 15) / HAL_AUDIO_SAMPLE_RATE;
    while (bytes == wanted) {
        bytes = 0;
        if (uac_host_device_read(s_input.device, (uint8_t *)in, wanted, &bytes, 0) != ESP_OK) break;
        for (size_t i = 0; i < bytes / frame_bytes; ++i) {
            int32_t sample = s_input.channels == 1 ? in[i] : (in[i * 2u] + in[i * 2u + 1u]) / 2;
            while (s_resample_phase < 1u << 15) {
                out[out_count++] =
                    (int16_t)(s_resample_last + (((sample - s_resample_last) * (int32_t)s_resample_phase) >> 15));
                if (out_count == HAL_AUDIO_USB_READ_FRAMES) {
                    s_capture(out, out_count, 1);
                    out_count = 0;
                }
                s_resample_phase += step;
            }
            s_resample_phase -= 1u << 15;
            s_resample_last = sample;
        }
    }
    if (out_count != 0) s_capture(out, out_count, 1);
}

static void hal_audio_usb_worker(void *arg) {
    (void)arg;
    int16_t pcm[HAL_AUDIO_BLOCK_FRAMES * 2u];
    uint32_t pending = 0;
    for (;;) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        bool stopping = atomic_load(&s_stopping);
        hal_audio_usb_stream_t *const streams[] = {&s_output, &s_input};
        for (size_t i = 0; i < 2; ++i) {
            if (stopping || (streams[i]->device != NULL && atomic_load(&streams[i]->disconnected) == streams[i]->device))
                (void)hal_audio_usb_close(streams[i]);
        }
        if (stopping && s_output.device == NULL && s_input.device == NULL && uac_host_uninstall() == ESP_OK) {
            portENTER_CRITICAL(&s_devices_lock);
            memset(s_devices, 0, sizeof(s_devices));
            portEXIT_CRITICAL(&s_devices_lock);
            xSemaphoreGive(s_mutex);
            atomic_store(&s_running, false);
            vTaskDelete(NULL);
        }
        if (atomic_load(&s_input.id) != 0) hal_audio_usb_record();
        uint32_t id = hal_audio_usb_selected();
        bool wrote = false;
        if (id != 0) {
            if (pending != id) {
                s_render(pcm, HAL_AUDIO_BLOCK_FRAMES, true);
                if (s_output.channels == 1) {
                    for (size_t i = 0; i < HAL_AUDIO_BLOCK_FRAMES; ++i)
                        pcm[i] = ((int32_t)pcm[i * 2u] + pcm[i * 2u + 1u]) / 2;
                }
            }
            wrote = uac_host_device_write(s_output.device, (uint8_t *)pcm,
                                          HAL_AUDIO_BLOCK_FRAMES * s_output.channels * sizeof(*pcm), 0) == ESP_OK;
        }
        pending = wrote ? 0 : id;
        xSemaphoreGive(s_mutex);
        if (!wrote) vTaskDelay(1);
    }
}

void hal_audio_usb_start(void) {
    if (s_mutex == NULL) s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_storage);
    atomic_store(&s_stopping, false);
}

static bool hal_audio_usb_install(void) {
    if (atomic_load(&s_running)) return true;
    const uac_host_driver_config_t config = {
        .create_background_task = true,
        .task_priority = 6,
        .stack_size = 4096,
        .core_id = tskNO_AFFINITY,
        .callback = hal_audio_usb_driver_event,
    };
    if (uac_host_install(&config) != ESP_OK) return false;
    atomic_store(&s_running, true);
    if (xTaskCreate(hal_audio_usb_worker, "usb_audio", 4608, NULL, 4, NULL) == pdPASS) return true;
    (void)uac_host_uninstall();
    atomic_store(&s_running, false);
    return false;
}

bool hal_audio_usb_stop(void) {
    atomic_store(&s_stopping, true);
    if (atomic_load(&s_running) || xSemaphoreTake(s_mutex, 0) != pdTRUE) return false;
    bool stopped = !atomic_load(&s_running);
    if (stopped) {
        portENTER_CRITICAL(&s_devices_lock);
        memset(s_devices, 0, sizeof(s_devices));
        portEXIT_CRITICAL(&s_devices_lock);
    }
    xSemaphoreGive(s_mutex);
    return stopped;
}

bool hal_audio_usb_present(void) {
    hal_audio_usb_info_t device;
    return hal_audio_usb_devices(false, &device, 1) != 0 || hal_audio_usb_devices(true, &device, 1) != 0;
}

size_t hal_audio_usb_devices(bool input, hal_audio_usb_info_t *devices, size_t capacity) {
    size_t count = 0;
    portENTER_CRITICAL(&s_devices_lock);
    for (size_t i = 0; i < HAL_AUDIO_USB_LIMIT && count < capacity; ++i) {
        if (s_devices[i].id != 0 && s_devices[i].input == input) devices[count++] = s_devices[i];
    }
    portEXIT_CRITICAL(&s_devices_lock);
    return count;
}

uint32_t IRAM_ATTR hal_audio_usb_selected(void) {
    return atomic_load_explicit(&s_output.id, memory_order_relaxed);
}

static hal_audio_usb_info_t hal_audio_usb_find(uint32_t id, bool input) {
    hal_audio_usb_info_t found = {0};
    portENTER_CRITICAL(&s_devices_lock);
    for (size_t i = 0; i < HAL_AUDIO_USB_LIMIT; ++i) {
        if (s_devices[i].id == id && s_devices[i].input == input) {
            found = s_devices[i];
            break;
        }
    }
    portEXIT_CRITICAL(&s_devices_lock);
    return found;
}

static uint32_t hal_audio_usb_rate_error(uint32_t rate) {
    return rate > HAL_AUDIO_SAMPLE_RATE ? rate - HAL_AUDIO_SAMPLE_RATE : HAL_AUDIO_SAMPLE_RATE - rate;
}

/* Picks a 16-bit format: the rate nearest ours, which an output must match,
 * then stereo to play and mono to record. */
static bool hal_audio_usb_format(uac_host_device_handle_t device, bool input, uac_host_stream_config_t *stream) {
    uac_host_dev_info_t info;
    if (uac_host_get_device_info(device, &info) != ESP_OK || info.type != (input ? UAC_STREAM_RX : UAC_STREAM_TX))
        return false;
    for (unsigned i = 1; i <= info.iface_alt_num; ++i) {
        uac_host_dev_alt_param_t alt;
        if (uac_host_get_device_alt_param(device, i, &alt) != ESP_OK ||
            alt.format != 1 || alt.bit_resolution != 16 || alt.subframe_size != 2 ||
            (alt.channels != 1 && alt.channels != 2)) continue;
        uint32_t rate = 0;
        if (alt.sample_freq_type == 0) {
            rate = HAL_AUDIO_SAMPLE_RATE;
            if (rate < alt.sample_freq_lower) rate = alt.sample_freq_lower;
            if (rate > alt.sample_freq_upper) rate = alt.sample_freq_upper;
        } else {
            for (unsigned f = 0; f < alt.sample_freq_type && f < UAC_FREQ_NUM_MAX; ++f) {
                if (hal_audio_usb_rate_error(alt.sample_freq[f]) < hal_audio_usb_rate_error(rate))
                    rate = alt.sample_freq[f];
            }
        }
        if (rate == 0 || (!input && rate != HAL_AUDIO_SAMPLE_RATE)) continue;
        uint32_t error = hal_audio_usb_rate_error(rate), best = hal_audio_usb_rate_error(stream->sample_freq);
        bool better_channels = input ? alt.channels < stream->channels : alt.channels > stream->channels;
        if (stream->channels == 0 || error < best || (error == best && better_channels)) {
            stream->channels = alt.channels;
            stream->sample_freq = rate;
        }
    }
    return stream->channels != 0;
}

/* The caller holds s_mutex. */
static bruce_result_t hal_audio_usb_open(hal_audio_usb_stream_t *stream, uint32_t id, bool input) {
    if (atomic_load(&s_stopping)) return BRUCE_ERR_BUSY;
    hal_audio_usb_info_t info = hal_audio_usb_find(id, input);
    if (info.id == 0) return BRUCE_ERR_NOT_FOUND;
    if (!hal_audio_usb_install() || hal_audio_usb_close(stream) != ESP_OK) return BRUCE_ERR_IO;
    const uac_host_device_config_t config = {
        .addr = info.address,
        .iface_num = info.interface,
        /* The worker sleeps for 10 ms at a time and can be held up for longer. */
        .buffer_size = HAL_AUDIO_BLOCK_FRAMES * 4u * (input ? 8u : 4u),
        .callback = hal_audio_usb_event,
        .callback_arg = stream,
    };
    uac_host_stream_config_t format = {.bit_resolution = 16};
    bruce_result_t result = BRUCE_OK;
    esp_err_t error = uac_host_device_open(&config, &stream->device);
    if (error != ESP_OK) {
        result = error == ESP_ERR_NOT_SUPPORTED ? BRUCE_ERR_UNSUPPORTED : BRUCE_ERR_IO;
    } else if (!hal_audio_usb_format(stream->device, input, &format)) {
        result = BRUCE_ERR_UNSUPPORTED;
    } else if (uac_host_device_start(stream->device, &format) != ESP_OK) {
        result = BRUCE_ERR_IO;
    }
    if (result != BRUCE_OK) {
        (void)hal_audio_usb_close(stream);
        return result;
    }
    stream->channels = format.channels;
    stream->rate = format.sample_freq;
    return BRUCE_OK;
}

bruce_result_t hal_audio_usb_select(uint32_t id, hal_audio_render_t render) {
    if (s_mutex == NULL) return id == 0 ? BRUCE_OK : BRUCE_ERR_NOT_INITIALIZED;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bruce_result_t result = BRUCE_OK;
    if (id == 0) {
        /* While stopping, the worker closes it. */
        if (!atomic_load(&s_stopping) && hal_audio_usb_close(&s_output) != ESP_OK) result = BRUCE_ERR_IO;
    } else if (id != hal_audio_usb_selected()) {
        result = hal_audio_usb_open(&s_output, id, false);
        if (result == BRUCE_OK) {
            s_render = render;
            atomic_store(&s_output.id, id);
        }
    }
    xSemaphoreGive(s_mutex);
    return result;
}

bruce_result_t hal_audio_usb_capture_start(uint32_t id, hal_audio_capture_t capture) {
    if (s_mutex == NULL) return BRUCE_ERR_NOT_INITIALIZED;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bruce_result_t result = hal_audio_usb_open(&s_input, id, true);
    if (result == BRUCE_OK) {
        s_capture = capture;
        s_resample_phase = 0;
        s_resample_last = 0;
        atomic_store(&s_input.id, id);
    }
    xSemaphoreGive(s_mutex);
    return result;
}

void hal_audio_usb_capture_stop(void) {
    if (s_mutex == NULL) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    (void)hal_audio_usb_close(&s_input);
    xSemaphoreGive(s_mutex);
}

bool hal_audio_usb_capturing(void) { return atomic_load(&s_input.id) != 0; }

#else
void hal_audio_usb_start(void) {}
#if CONFIG_SOC_USB_OTG_SUPPORTED
void hal_audio_usb_discover(uint8_t address, const usb_config_desc_t *config) {
    (void)address;
    (void)config;
}
#endif
bool hal_audio_usb_stop(void) { return true; }
void hal_audio_usb_removed(uint8_t address) { (void)address; }
bool hal_audio_usb_present(void) { return false; }
size_t hal_audio_usb_devices(bool input, hal_audio_usb_info_t *devices, size_t capacity) {
    (void)input;
    (void)devices;
    (void)capacity;
    return 0;
}
uint32_t IRAM_ATTR hal_audio_usb_selected(void) { return 0; }
bruce_result_t hal_audio_usb_select(uint32_t id, hal_audio_render_t render) {
    (void)render;
    return id == 0 ? BRUCE_OK : BRUCE_ERR_UNSUPPORTED;
}
bruce_result_t hal_audio_usb_capture_start(uint32_t id, hal_audio_capture_t capture) {
    (void)id;
    (void)capture;
    return BRUCE_ERR_UNSUPPORTED;
}
void hal_audio_usb_capture_stop(void) {}
bool hal_audio_usb_capturing(void) { return false; }
#endif
