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

static portMUX_TYPE s_devices_lock = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t s_mutex_storage;
static SemaphoreHandle_t s_mutex;
static bruce_audio_output_t s_outputs[BRUCE_AUDIO_USB_OUTPUT_LIMIT];
static uint32_t s_next_id;
static atomic_uint s_selected;
static atomic_bool s_stopping;
static atomic_bool s_running;
static _Atomic(uac_host_device_handle_t) s_disconnected;
static uac_host_device_handle_t s_device;
static hal_audio_render_t s_render;
static uint8_t s_channels;

static void hal_audio_usb_add(uint8_t address, uint8_t interface) {
    portENTER_CRITICAL(&s_devices_lock);
    bruce_audio_output_t *slot = NULL;
    for (size_t i = 0; i < BRUCE_AUDIO_USB_OUTPUT_LIMIT; ++i) {
        bruce_audio_output_t *entry = &s_outputs[i];
        if (entry->id != 0 && entry->address == address && entry->interface == interface) {
            slot = NULL;
            break;
        }
        if (slot == NULL && entry->id == 0) slot = entry;
    }
    if (slot != NULL) {
        if (++s_next_id == 0) ++s_next_id;
        *slot = (bruce_audio_output_t){.id = s_next_id, .address = address, .interface = interface};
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
        for (int i = 0; i < interface->bNumEndpoints; ++i) {
            int endpoint_offset = offset;
            const usb_ep_desc_t *endpoint = usb_parse_endpoint_descriptor_by_index(
                interface, i, config->wTotalLength, &endpoint_offset);
            if (endpoint != NULL && (endpoint->bEndpointAddress & 0x80) == 0 &&
                (endpoint->bmAttributes & 3) == 1) {
                hal_audio_usb_add(address, interface->bInterfaceNumber);
                break;
            }
        }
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
    for (size_t i = 0; i < BRUCE_AUDIO_USB_OUTPUT_LIMIT; ++i) {
        if (s_outputs[i].address == address) s_outputs[i] = (bruce_audio_output_t){0};
    }
    portEXIT_CRITICAL(&s_devices_lock);
}

static void hal_audio_usb_event(uac_host_device_handle_t device, uac_host_device_event_t event, void *arg) {
    (void)arg;
    if (event == UAC_HOST_DRIVER_EVENT_DISCONNECTED) atomic_store(&s_disconnected, device);
}

static esp_err_t hal_audio_usb_close(void) {
    atomic_store(&s_selected, 0);
    if (s_device == NULL) return ESP_OK;
    esp_err_t err = uac_host_device_close(s_device);
    if (err == ESP_OK) {
        uac_host_device_handle_t closed = s_device;
        atomic_compare_exchange_strong(&s_disconnected, &closed, NULL);
        s_device = NULL;
    }
    return err;
}

static void hal_audio_usb_worker(void *arg) {
    (void)arg;
    int16_t pcm[HAL_AUDIO_BLOCK_FRAMES * 2u];
    uint32_t pending = 0;
    for (;;) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        bool stopping = atomic_load(&s_stopping);
        if (stopping || (s_device != NULL && atomic_load(&s_disconnected) == s_device))
            (void)hal_audio_usb_close();
        if (stopping && s_device == NULL && uac_host_uninstall() == ESP_OK) {
            portENTER_CRITICAL(&s_devices_lock);
            memset(s_outputs, 0, sizeof(s_outputs));
            portEXIT_CRITICAL(&s_devices_lock);
            xSemaphoreGive(s_mutex);
            atomic_store(&s_running, false);
            vTaskDelete(NULL);
        }
        uint32_t id = hal_audio_usb_selected();
        bool wrote = false;
        if (id != 0) {
            if (pending != id) {
                s_render(pcm, HAL_AUDIO_BLOCK_FRAMES, true);
                if (s_channels == 1) {
                    for (size_t i = 0; i < HAL_AUDIO_BLOCK_FRAMES; ++i)
                        pcm[i] = ((int32_t)pcm[i * 2u] + pcm[i * 2u + 1u]) / 2;
                }
            }
            wrote = uac_host_device_write(s_device, (uint8_t *)pcm,
                                          HAL_AUDIO_BLOCK_FRAMES * s_channels * sizeof(*pcm), 0) == ESP_OK;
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
    if (xTaskCreate(hal_audio_usb_worker, "usb_audio", 4096, NULL, 4, NULL) == pdPASS) return true;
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
        memset(s_outputs, 0, sizeof(s_outputs));
        portEXIT_CRITICAL(&s_devices_lock);
    }
    xSemaphoreGive(s_mutex);
    return stopped;
}

size_t hal_audio_usb_outputs(bruce_audio_output_t *outputs, size_t capacity) {
    size_t count = 0;
    portENTER_CRITICAL(&s_devices_lock);
    for (size_t i = 0; i < BRUCE_AUDIO_USB_OUTPUT_LIMIT && count < capacity; ++i) {
        if (s_outputs[i].id != 0) outputs[count++] = s_outputs[i];
    }
    portEXIT_CRITICAL(&s_devices_lock);
    return count;
}

uint32_t IRAM_ATTR hal_audio_usb_selected(void) {
    return atomic_load_explicit(&s_selected, memory_order_relaxed);
}

static bruce_audio_output_t hal_audio_usb_find(uint32_t id) {
    bruce_audio_output_t found = {0};
    portENTER_CRITICAL(&s_devices_lock);
    for (size_t i = 0; i < BRUCE_AUDIO_USB_OUTPUT_LIMIT; ++i) {
        if (s_outputs[i].id == id) {
            found = s_outputs[i];
            break;
        }
    }
    portEXIT_CRITICAL(&s_devices_lock);
    return found;
}

static bool hal_audio_usb_format(uac_host_device_handle_t device, uac_host_stream_config_t *stream) {
    uac_host_dev_info_t info;
    if (uac_host_get_device_info(device, &info) != ESP_OK || info.type != UAC_STREAM_TX) return false;
    for (unsigned i = 1; i <= info.iface_alt_num; ++i) {
        uac_host_dev_alt_param_t alt;
        if (uac_host_get_device_alt_param(device, i, &alt) != ESP_OK ||
            alt.format != 1 || alt.bit_resolution != 16 || alt.subframe_size != 2 ||
            (alt.channels != 1 && alt.channels != 2)) continue;
        bool rate = false;
        if (alt.sample_freq_type == 0) {
            rate = alt.sample_freq_lower <= HAL_AUDIO_SAMPLE_RATE && HAL_AUDIO_SAMPLE_RATE <= alt.sample_freq_upper;
        } else {
            for (unsigned f = 0; f < alt.sample_freq_type && f < UAC_FREQ_NUM_MAX; ++f)
                rate |= alt.sample_freq[f] == HAL_AUDIO_SAMPLE_RATE;
        }
        if (rate && alt.channels > stream->channels) stream->channels = alt.channels;
    }
    return stream->channels != 0;
}

bruce_result_t hal_audio_usb_select(uint32_t id, hal_audio_render_t render) {
    if (s_mutex == NULL) return id == 0 ? BRUCE_OK : BRUCE_ERR_NOT_INITIALIZED;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bruce_result_t result = BRUCE_OK;
    bruce_audio_output_t output = hal_audio_usb_find(id);
    if (atomic_load(&s_stopping)) {
        result = id == 0 ? BRUCE_OK : BRUCE_ERR_BUSY;
    } else if (id != 0 && output.id == 0) {
        result = BRUCE_ERR_NOT_FOUND;
    } else if (id != 0 && !hal_audio_usb_install()) {
        result = BRUCE_ERR_IO;
    } else if (id != hal_audio_usb_selected() || (id == 0 && s_device != NULL)) {
        if (hal_audio_usb_close() != ESP_OK) {
            result = BRUCE_ERR_IO;
        } else if (id != 0) {
            const uac_host_device_config_t config = {
                .addr = output.address,
                .iface_num = output.interface,
                .buffer_size = HAL_AUDIO_BLOCK_FRAMES * 4u * 4u,
                .callback = hal_audio_usb_event,
            };
            uac_host_stream_config_t stream = {.bit_resolution = 16, .sample_freq = HAL_AUDIO_SAMPLE_RATE};
            esp_err_t open_result = uac_host_device_open(&config, &s_device);
            if (open_result != ESP_OK) {
                result = open_result == ESP_ERR_NOT_SUPPORTED ? BRUCE_ERR_UNSUPPORTED : BRUCE_ERR_IO;
            } else if (!hal_audio_usb_format(s_device, &stream)) {
                result = BRUCE_ERR_UNSUPPORTED;
            } else if (uac_host_device_start(s_device, &stream) != ESP_OK) {
                result = BRUCE_ERR_IO;
            } else {
                s_render = render;
                s_channels = stream.channels;
                atomic_store(&s_selected, id);
            }
            if (result != BRUCE_OK) (void)hal_audio_usb_close();
        }
    }
    xSemaphoreGive(s_mutex);
    return result;
}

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
size_t hal_audio_usb_outputs(bruce_audio_output_t *outputs, size_t capacity) {
    (void)outputs;
    (void)capacity;
    return 0;
}
uint32_t IRAM_ATTR hal_audio_usb_selected(void) { return 0; }
bruce_result_t hal_audio_usb_select(uint32_t id, hal_audio_render_t render) {
    (void)render;
    return id == 0 ? BRUCE_OK : BRUCE_ERR_UNSUPPORTED;
}
#endif
