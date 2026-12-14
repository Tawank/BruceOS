#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/audio.h"
#include "hal/hal.h"
#include "sdkconfig.h"

#define HAL_AUDIO_SAMPLE_RATE 48000u
#define HAL_AUDIO_BLOCK_FRAMES 240u

typedef void (*hal_audio_render_t)(int16_t *samples, size_t frames, bool usb);

typedef struct {
    bruce_result_t (*pcm_start)(const hal_device_t *device, hal_audio_render_t render);
    bool (*pcm_running)(const hal_device_t *device);
    void (*pcm_idle)(const hal_device_t *device);
    bruce_result_t (*tone)(const hal_device_t *device, uint32_t hz, uint32_t ms, uint32_t volume);
} hal_audio_api_t;

bool hal_audio_board_pcm(void);
bruce_result_t hal_audio_board_start(hal_audio_render_t render);
bool hal_audio_board_running(void);
void hal_audio_board_idle(void);
bruce_result_t hal_audio_board_tone(uint32_t hz, uint32_t ms, uint32_t volume);

void hal_audio_usb_start(void);
bool hal_audio_usb_stop(void);
void hal_audio_usb_removed(uint8_t address);
size_t hal_audio_usb_outputs(bruce_audio_output_t *outputs, size_t capacity);
uint32_t hal_audio_usb_selected(void);
bruce_result_t hal_audio_usb_select(uint32_t id, hal_audio_render_t render);

#if CONFIG_SOC_USB_OTG_SUPPORTED
#include "usb/usb_types_ch9.h"
void hal_audio_usb_discover(uint8_t address, const usb_config_desc_t *config);
#endif
