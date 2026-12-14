#include "input_encoder.h"

#include "input_common.h"

#include "core/led/led.h"
#include "hal/hal_encoder.h"

/* PREV/NEXT rather than UP/DOWN: every screen that handles UP/DOWN takes
 * them as the same, and some (the system menu's carousel) only take these. */
static void input_encoder__step(int32_t code, int direction) {
    input__emit(BRUCE_INPUT_ENCODER, BRUCE_INPUT_PRESS, code, 1);
    input__emit(BRUCE_INPUT_ENCODER, BRUCE_INPUT_RELEASE, code, 0);
    led__encoder_step(direction);
}

void input_encoder__poll(void) {
    int detents = hal_encoder_read(hal_device_first(HAL_CLASS_ENCODER));
    for (; detents > 0; --detents) input_encoder__step(BRUCE_INPUT_CODE_NEXT, 1);
    for (; detents < 0; ++detents) input_encoder__step(BRUCE_INPUT_CODE_PREV, -1);
}

bool input_encoder__busy(void) { return input__has_encoder(); }
