#include "hal/hal_audio.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const hal_audio_api_t *hal_audio_board_api(const hal_device_t **device) {
#if CONFIG_BRUCE_QEMU_TEST_MODE
    *device = NULL;
#else
    *device = hal_device_first(HAL_CLASS_AUDIO);
#endif
    return *device != NULL ? (*device)->driver->api : NULL;
}

bool hal_audio_board_pcm(void) {
    const hal_device_t *device;
    const hal_audio_api_t *api = hal_audio_board_api(&device);
    return api != NULL && api->pcm_start != NULL;
}

bruce_result_t hal_audio_board_start(hal_audio_render_t render) {
    const hal_device_t *device;
    const hal_audio_api_t *api = hal_audio_board_api(&device);
    return api != NULL && api->pcm_start != NULL ? api->pcm_start(device, render) : BRUCE_OK;
}

bool hal_audio_board_running(void) {
    const hal_device_t *device;
    const hal_audio_api_t *api = hal_audio_board_api(&device);
    return api != NULL && api->pcm_running != NULL && api->pcm_running(device);
}

void hal_audio_board_idle(void) {
    const hal_device_t *device;
    const hal_audio_api_t *api = hal_audio_board_api(&device);
    if (api != NULL && api->pcm_idle != NULL) api->pcm_idle(device);
}

bruce_result_t hal_audio_board_tone(uint32_t hz, uint32_t ms, uint32_t volume) {
    const hal_device_t *device;
    const hal_audio_api_t *api = hal_audio_board_api(&device);
#if CONFIG_BRUCE_QEMU_TEST_MODE
    vTaskDelay(pdMS_TO_TICKS(ms));
#endif
    return api != NULL && api->tone != NULL ? api->tone(device, hz, ms, volume) : BRUCE_OK;
}
