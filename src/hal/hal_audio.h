#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hal/hal.h"
#include "sdkconfig.h"

#define HAL_AUDIO_SAMPLE_RATE 48000u
#define HAL_AUDIO_BLOCK_FRAMES 240u

/* Fills the next block with 16-bit stereo to play. May run in an ISR. */
typedef void (*hal_audio_render_t)(int16_t *samples, size_t frames, bool usb);
/* Takes recorded 16-bit PCM at HAL_AUDIO_SAMPLE_RATE. May run in an ISR. */
typedef void (*hal_audio_capture_t)(const int16_t *samples, size_t frames, uint8_t channels);

/* An audio device plays, records or both (a codec), by the operations it has. */
typedef struct {
    bruce_result_t (*pcm_start)(const hal_device_t *device, hal_audio_render_t render);
    bool (*pcm_running)(const hal_device_t *device);
    void (*pcm_idle)(const hal_device_t *device);
    /* Stops playback and lets go of the pins, for another device to use. */
    void (*pcm_release)(const hal_device_t *device);
    bruce_result_t (*tone)(const hal_device_t *device, uint32_t hz, uint32_t ms, uint32_t volume);
    bruce_result_t (*capture_start)(const hal_device_t *device, hal_audio_capture_t capture);
    void (*capture_stop)(const hal_device_t *device);
} hal_audio_api_t;

/* ---- The board's devices ---------------------------------------------------- */

/* The board's ready outputs or inputs, in board order. Returns how many were stored. */
size_t hal_audio_board_devices(bool input, const hal_device_t **devices, size_t capacity);
/* The output or input in use: the selected one, else the first. NULL: none. */
const hal_device_t *hal_audio_board_device(bool input);
/* Not while the old input records. Stops the old output; the next hal_audio_board_start() uses the new one. */
void hal_audio_board_select(bool input, const hal_device_t *device);

bool hal_audio_board_pcm(void);
/* BRUCE_ERR_BUSY while the input records on pins the output needs. */
bruce_result_t hal_audio_board_start(hal_audio_render_t render);
bool hal_audio_board_running(void);
void hal_audio_board_idle(void);
bruce_result_t hal_audio_board_tone(uint32_t hz, uint32_t ms, uint32_t volume);

/* The output and input in use are wired to a common pin, so only one can run. */
bool hal_audio_board_shares_pins(void);
/* Takes the pins from the output if they share any. */
bruce_result_t hal_audio_board_capture_start(hal_audio_capture_t capture);
void hal_audio_board_capture_stop(void);

/* ---- USB audio -------------------------------------------------------------- */

#define HAL_AUDIO_USB_LIMIT 8u
/* USB IDs start here; smaller ones are free for the board's devices. */
#define HAL_AUDIO_USB_ID_FIRST 0x10000u

typedef struct {
    uint32_t id;
    uint8_t address;
    uint8_t interface;
    bool input;
} hal_audio_usb_info_t;

void hal_audio_usb_start(void);
bool hal_audio_usb_stop(void);
void hal_audio_usb_removed(uint8_t address);
/* Any USB audio output or input is plugged in. */
bool hal_audio_usb_present(void);
size_t hal_audio_usb_devices(bool input, hal_audio_usb_info_t *devices, size_t capacity);
uint32_t hal_audio_usb_selected(void);
bruce_result_t hal_audio_usb_select(uint32_t id, hal_audio_render_t render);
bruce_result_t hal_audio_usb_capture_start(uint32_t id, hal_audio_capture_t capture);
void hal_audio_usb_capture_stop(void);
/* False once the recording microphone is unplugged. */
bool hal_audio_usb_capturing(void);

#if CONFIG_SOC_USB_OTG_SUPPORTED
#include "usb/usb_types_ch9.h"
void hal_audio_usb_discover(uint8_t address, const usb_config_desc_t *config);
#endif
