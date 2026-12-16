#include "audio_js.h"

#include <stdbool.h>
#include <stdint.h>

#include "core_sdk/audio.h"
#include "core_sdk/display.h"
#include "core_sdk/input.h"
#include "core_sdk/runtime.h"
#include "core_sdk/storage.h"
#include "storage_js.h"

JSValue native_tone(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    (void)this_val;
    if (argc < 2 || !JS_IsNumber(ctx, argv[0]) || !JS_IsNumber(ctx, argv[1])) {
        return JS_ThrowTypeError(ctx, "audio.tone(frequencyHz:int, durationMs:int, nonBlocking?:bool)");
    }

    int frequency = 0;
    int duration = 0;
    JS_ToInt32(ctx, &frequency, argv[0]);
    JS_ToInt32(ctx, &duration, argv[1]);
    bool non_blocking = argc > 2 && JS_ToBool(ctx, argv[2]);
    if (frequency < (int)BRUCE_AUDIO_MIN_FREQUENCY_HZ || frequency > (int)BRUCE_AUDIO_MAX_FREQUENCY_HZ ||
        duration <= 0 || duration > (int)BRUCE_AUDIO_MAX_TONE_DURATION_MS) {
        return JS_ThrowRangeError(ctx, "audio.tone arguments out of range");
    }

    bruce_result_t result = audio__tone((uint32_t)frequency, (uint32_t)duration, non_blocking);
    if (result != BRUCE_OK) return JS_ThrowInternalError(ctx, "audio.tone failed: %d", (int)result);
    return JS_UNDEFINED;
}

/* Bruce firmware API: playFile blocks until the file ends or a key press stops it. */
JSValue native_playFile(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    (void)this_val;
    char path[BRUCE_STORAGE_PATH_MAX];
    if (argc < 1 || !storage_js_path(ctx, argv[0], false, path) || audio__file_play(path) != BRUCE_OK) {
        return JS_NewBool(false);
    }
    (void)display__present_pending();
    int32_t code;
    while (audio__file_is_open()) {
        bruce_result_t result = input__wait(50, &code);
        /* A key, or the script being stopped while in the background, ends it. */
        if (result == BRUCE_OK || (result != BRUCE_ERR_TIMEOUT && runtime__delay(50) != BRUCE_OK)) {
            audio__file_stop();
        }
    }
    return JS_NewBool(true);
}
