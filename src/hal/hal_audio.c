#include "hal/hal_audio.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const hal_device_t *s_output; /* Selected; NULL: the board's first. */
static const hal_device_t *s_input;
static const hal_device_t *s_recording;

static const hal_audio_api_t *hal_audio_api(const hal_device_t *device) {
    return device != NULL ? device->driver->api : NULL;
}

size_t hal_audio_board_devices(bool input, const hal_device_t **devices, size_t capacity) {
    size_t count = 0;
#if !CONFIG_BRUCE_QEMU_TEST_MODE
    for (size_t i = 0; i < hal_board.device_count && count < capacity; ++i) {
        const hal_device_t *device = hal_board.devices[i];
        if (device->driver == NULL || device->driver->class_id != HAL_CLASS_AUDIO || !hal_device_ready(device)) continue;
        const hal_audio_api_t *api = hal_audio_api(device);
        bool usable = input ? api->capture_start != NULL : api->pcm_start != NULL || api->tone != NULL;
        /* A codec driver records only where the board wires its data pin. */
        if (input && api->pcm_start != NULL && hal_device_pin(device, "data_in") == NULL) usable = false;
        if (usable) devices[count++] = device;
    }
#else
    (void)input;
    (void)devices;
    (void)capacity;
#endif
    return count;
}

const hal_device_t *hal_audio_board_device(bool input) {
    const hal_device_t *device = input ? s_input : s_output;
    if (device == NULL) (void)hal_audio_board_devices(input, &device, 1);
    return device;
}

void hal_audio_board_select(bool input, const hal_device_t *device) {
    if (input) {
        s_input = device;
        return;
    }
    const hal_device_t *previous = hal_audio_board_device(false);
    s_output = device;
    if (previous == hal_audio_board_device(false)) return;
    const hal_audio_api_t *api = hal_audio_api(previous);
    if (api != NULL && api->pcm_release != NULL) api->pcm_release(previous);
}

static bool hal_audio_shares_pins(const hal_device_t *a, const hal_device_t *b) {
    if (a == NULL || b == NULL || a == b) return false;
    for (size_t i = 0; i < a->pin_count; ++i) {
        for (size_t j = 0; j < b->pin_count; ++j) {
            const hal_pin_t *first = &a->pins[i].pin, *second = &b->pins[j].pin;
            if (first->controller == second->controller && first->number == second->number) return true;
        }
    }
    return false;
}

bool hal_audio_board_shares_pins(void) {
    return hal_audio_shares_pins(hal_audio_board_device(false), hal_audio_board_device(true));
}

bool hal_audio_board_pcm(void) {
    const hal_audio_api_t *api = hal_audio_api(hal_audio_board_device(false));
    return api != NULL && api->pcm_start != NULL;
}

bruce_result_t hal_audio_board_start(hal_audio_render_t render) {
    const hal_device_t *device = hal_audio_board_device(false);
    const hal_audio_api_t *api = hal_audio_api(device);
    if (api == NULL || api->pcm_start == NULL) return BRUCE_OK;
    if (hal_audio_shares_pins(device, s_recording)) return BRUCE_ERR_BUSY;
    return api->pcm_start(device, render);
}

bool hal_audio_board_running(void) {
    const hal_device_t *device = hal_audio_board_device(false);
    const hal_audio_api_t *api = hal_audio_api(device);
    return api != NULL && api->pcm_running != NULL && api->pcm_running(device);
}

void hal_audio_board_idle(void) {
    const hal_device_t *device = hal_audio_board_device(false);
    const hal_audio_api_t *api = hal_audio_api(device);
    if (api != NULL && api->pcm_idle != NULL) api->pcm_idle(device);
}

bruce_result_t hal_audio_board_tone(uint32_t hz, uint32_t ms, uint32_t volume) {
    const hal_device_t *device = hal_audio_board_device(false);
    const hal_audio_api_t *api = hal_audio_api(device);
#if CONFIG_BRUCE_QEMU_TEST_MODE
    vTaskDelay(pdMS_TO_TICKS(ms));
#endif
    return api != NULL && api->tone != NULL ? api->tone(device, hz, ms, volume) : BRUCE_OK;
}

bruce_result_t hal_audio_board_capture_start(hal_audio_capture_t capture) {
    const hal_device_t *device = hal_audio_board_device(true);
    if (device == NULL) return BRUCE_ERR_NOT_FOUND;
    if (s_recording != NULL) return BRUCE_ERR_BUSY;
    const hal_device_t *output = hal_audio_board_device(false);
    const hal_audio_api_t *output_api = hal_audio_api(output);
    if (hal_audio_shares_pins(device, output) && output_api->pcm_release != NULL) output_api->pcm_release(output);
    bruce_result_t result = hal_audio_api(device)->capture_start(device, capture);
    if (result == BRUCE_OK) s_recording = device;
    return result;
}

void hal_audio_board_capture_stop(void) {
    if (s_recording == NULL) return;
    hal_audio_api(s_recording)->capture_stop(s_recording);
    s_recording = NULL;
}
