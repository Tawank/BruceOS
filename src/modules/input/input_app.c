#include "input_app.h"

#include "sdkconfig.h"
#include <string.h>

#include "input_buttons.h"
#include "input_common.h"
#include "input_encoder.h"
#include "input_hotkey.h"
#include "input_keyboard.h"
#if CONFIG_BRUCE_TOUCH_ENABLED
#include "input_touch.h"
#endif

#include "core/device/device.h"
#include "core/hid/hid_keyboard.h"
#include "core_sdk/input.h"
#include "core_sdk/process.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"

#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "sdkconfig.h"


/* An encoder is decoded by polling: a fast turn passes a whole detent
 * within the usual period, and steps between two polls are lost. */
#define INPUT__ENCODER_POLL_PERIOD_MS 5

uint64_t input__now_ms(void) { return runtime__now(); }

void input__emit_at(
    bruce_input_type_t type, bruce_input_action_t action, int32_t code, int32_t value, uint64_t timestamp_ms
) {
    bruce_input_event_t event = {
        .type = type,
        .action = action,
        .code = code,
        .value = type == BRUCE_INPUT_KEY && value == 0 ? code : value,
        .timestamp_ms = timestamp_ms,
    };
    (void)input__inject(&event);
}

void input__emit(bruce_input_type_t type, bruce_input_action_t action, int32_t code, int32_t value) {
    input__emit_at(type, action, code, value, 0);
}

static bruce_result_t input_app__init(void) {
    /* USB and Bluetooth keyboards' chords run the same hotkeys. */
    hid_keyboard__set_chord_handler(input_hotkey__queue_chord);
#if !CONFIG_BRUCE_QEMU_TEST_MODE
    input_buttons__init();
    input_keyboard__init();
#if CONFIG_BRUCE_TOUCH_ENABLED
    input_touch__init();
#endif
#endif
    return BRUCE_OK;
}

static void input_app__poll(void) {
    input_hotkey__run_queued();
#if !CONFIG_BRUCE_QEMU_TEST_MODE
    input_buttons__poll();
    input_keyboard__poll();
#if CONFIG_BRUCE_TOUCH_ENABLED
    input_touch__poll();
#endif
    input_encoder__poll();
    device__idle_poll();
#endif
}

int input_app_main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        stdio__printf("Inspect input devices.\n");
        return BRUCE_OK;
    }

    bruce_result_t result = input_app__init();
    if (result != BRUCE_OK) { return result; }

    uint32_t period_ms = input__has_encoder() && CONFIG_BRUCE_INPUT_POLL_PERIOD_MS > INPUT__ENCODER_POLL_PERIOD_MS
                             ? INPUT__ENCODER_POLL_PERIOD_MS
                             : CONFIG_BRUCE_INPUT_POLL_PERIOD_MS;
    while (process__current_signal() == 0) {
        input_app__poll();
#if CONFIG_BRUCE_QEMU_TEST_MODE
        result = runtime__sleep(period_ms);
        if (result != BRUCE_OK && process__current_signal() == 0) { return result; }
#else
        /* Polls while something is held; otherwise, where the chip light-sleeps,
         * waits for a key, touch or button interrupt. */
        bool busy = input_keyboard__busy() || input_buttons__busy() || input_encoder__busy();
        (void)device__wait(DEVICE__WAITER_INPUT, busy, period_ms);
#endif
    }
    return BRUCE_OK;
}
