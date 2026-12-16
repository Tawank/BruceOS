#include "remote_listen.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

#include "core_sdk/input.h"
#include "core_sdk/ir.h"
#include "core_sdk/memory.h"
#include "core_sdk/process.h"
#include "core_sdk/rf.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "remote_file.h"

#define REMOTE_LISTEN__POLL_MS 20
#define REMOTE_LISTEN__HEARD_SIZE 8192u /* One raw IR signal, as text. */
/* A remote sends a press several times over: the same button heard again
 * within this of the last time is still that press. */
#define REMOTE_LISTEN__SAME_PRESS_MS 250u

/* A button's name, as the key it presses. */
static const struct {
    const char *name;
    int32_t code;
} s_keys[] = {
    {"UP", BRUCE_INPUT_CODE_UP},
    {"DOWN", BRUCE_INPUT_CODE_DOWN},
    {"LEFT", BRUCE_INPUT_CODE_LEFT},
    {"RIGHT", BRUCE_INPUT_CODE_RIGHT},
    {"OK", BRUCE_INPUT_CODE_SELECT},
    {"SELECT", BRUCE_INPUT_CODE_SELECT},
    {"ENTER", BRUCE_INPUT_CODE_SELECT},
    {"BACK", BRUCE_INPUT_CODE_BACK},
    {"EXIT", BRUCE_INPUT_CODE_BACK},
    {"MENU", BRUCE_INPUT_CODE_MENU},
    {"HOME", BRUCE_INPUT_CODE_HOME},
    {"PREV", BRUCE_INPUT_CODE_PREV},
    {"NEXT", BRUCE_INPUT_CODE_NEXT},
};

static bool remote_listen__key_of(const char *name, int32_t *out_code) {
    for (size_t i = 0; i < sizeof(s_keys) / sizeof(s_keys[0]); ++i) {
        if (strcasecmp(s_keys[i].name, name) == 0) {
            *out_code = s_keys[i].code;
            return true;
        }
    }
    return false;
}

size_t remote_listen__key_buttons(const remote_t *remote) {
    size_t count = 0;
    int32_t code = 0;
    for (size_t i = 0; i < remote->count; ++i) count += remote_listen__key_of(remote->signals[i].name, &code);
    return count;
}

typedef struct {
    const remote_button_t *button;
    int32_t code;
} remote_listen__key_t;

typedef struct {
    remote_t remote;
    remote_listen__key_t keys[32];
    size_t key_count;
    size_t last;         /* The key pressed last; key_count: none. */
    uint64_t last_heard; /* When it was last heard. */
    size_t module;       /* RF: the module listened to. */
    char *heard;         /* IR: ir__listen_take()'s. */
    bruce_rf_burst_t *burst;
} remote_listen__t;

static void remote_listen__press(remote_listen__t *listen, size_t index) {
    uint64_t now = runtime__now();
    bool same = index == listen->last && now - listen->last_heard < REMOTE_LISTEN__SAME_PRESS_MS;
    listen->last = index;
    listen->last_heard = now;
    if (same) return;
    bruce_input_event_t event = {.type = BRUCE_INPUT_BUTTON, .action = BRUCE_INPUT_PRESS,
                                 .code = listen->keys[index].code, .value = 1};
    (void)input__inject(&event);
    event.action = BRUCE_INPUT_RELEASE;
    event.value = 0;
    (void)input__inject(&event);
}

/* The keys the remote has; Sub-GHz ones only with a decoded key, on the
 * first one's frequency. */
static size_t remote_listen__map(remote_listen__t *listen) {
    const remote_t *remote = &listen->remote;
    uint32_t khz = 0;
    for (size_t i = 0; i < remote->count && listen->key_count < sizeof(listen->keys) / sizeof(listen->keys[0]); ++i) {
        const remote_button_t *button = &remote->signals[i];
        int32_t code = 0;
        if (!remote_listen__key_of(button->name, &code)) continue;
        if (remote->kind == REMOTE_KIND_SUB) {
            if (!button->has_key) {
                stdio__printf("remote: skipping %s: a raw signal, it can't be told apart yet\n", button->name);
                continue;
            }
            if (khz == 0) khz = button->frequency_khz;
            if (button->frequency_khz != khz) {
                stdio__printf("remote: skipping %s: on another frequency than the others\n", button->name);
                continue;
            }
        } else if (button->extra == NULL) {
            continue;
        }
        listen->keys[listen->key_count++] = (remote_listen__key_t){button, code};
    }
    return listen->key_count;
}

/* The first RF module that tunes `khz`. */
static bool remote_listen__module(uint32_t khz, size_t *out_index) {
    for (size_t i = 0; i < rf__count(); ++i) {
        bruce_rf_module_t info;
        if (rf__info(i, &info) != BRUCE_OK) continue;
        for (uint8_t b = 0; b < info.band_count; ++b) {
            if (khz >= info.bands[b].min_khz && khz <= info.bands[b].max_khz) {
                *out_index = i;
                return true;
            }
        }
    }
    return false;
}

static bruce_result_t remote_listen__start(remote_listen__t *listen) {
    if (listen->remote.kind == REMOTE_KIND_IR) {
        if (ir__rx_pin() < 0) {
            stdio__printf("remote: no IR receiver on this device\n");
            return BRUCE_ERR_UNSUPPORTED;
        }
        listen->heard = memory__malloc(REMOTE_LISTEN__HEARD_SIZE);
        if (listen->heard == NULL) return BRUCE_ERR_NO_MEMORY;
        bruce_result_t result = ir__listen_start();
        if (result == BRUCE_ERR_BUSY) stdio__printf("remote: the IR receiver is in use by another app\n");
        return result;
    }
    uint32_t khz = listen->keys[0].button->frequency_khz;
    if (!remote_listen__module(khz, &listen->module)) {
        stdio__printf("remote: no RF module tunes %lu kHz\n", (unsigned long)khz);
        return BRUCE_ERR_UNSUPPORTED;
    }
    listen->burst = memory__malloc(sizeof(*listen->burst));
    if (listen->burst == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_rf_listen_t config = {.frequency_khz = khz};
    bruce_result_t result = rf__listen(listen->module, &config);
    if (result == BRUCE_ERR_BUSY) stdio__printf("remote: the RF module is in use by another app\n");
    return result;
}

static void remote_listen__stop(remote_listen__t *listen) {
    if (listen->remote.kind == REMOTE_KIND_IR) (void)ir__listen_stop();
    else (void)rf__listen_stop(listen->module);
}

/* What was heard since the last call, pressed. */
static void remote_listen__poll(remote_listen__t *listen) {
    if (listen->remote.kind == REMOTE_KIND_IR) {
        while (ir__listen_take(listen->heard, REMOTE_LISTEN__HEARD_SIZE) == BRUCE_OK) {
            for (size_t i = 0; i < listen->key_count; ++i) {
                if (ir__record_matches(listen->keys[i].button->extra, listen->heard)) {
                    remote_listen__press(listen, i);
                    break;
                }
            }
        }
        return;
    }
    while (rf__burst_read(listen->module, listen->burst) == BRUCE_OK) {
        if (!listen->burst->decoded) continue;
        for (size_t i = 0; i < listen->key_count; ++i) {
            const remote_button_t *button = listen->keys[i].button;
            if (button->key == listen->burst->code.code && button->bits == listen->burst->code.bits) {
                remote_listen__press(listen, i);
                break;
            }
        }
    }
}

bruce_result_t remote_listen__run(const char *path) {
    remote_listen__t *listen = memory__calloc(1, sizeof(*listen));
    if (listen == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = remote__load(&listen->remote, path);
    if (result != BRUCE_OK) {
        stdio__printf("remote: can't read %s (%s)\n", path, result__to_string(result));
    } else if (remote_listen__map(listen) == 0) {
        stdio__printf("remote: %s has no button named UP, DOWN, LEFT, RIGHT, OK, BACK or EXIT\n", path);
        result = BRUCE_ERR_NOT_FOUND;
    } else {
        listen->last = listen->key_count;
        result = remote_listen__start(listen);
    }
    if (result == BRUCE_OK) {
        stdio__printf("remote: listening for %u buttons of %s\n", (unsigned)listen->key_count, path);
        /* Until stopped: process kill, or Ctrl+C in the terminal. */
        while (process__current_signal() == 0 && runtime__delay(REMOTE_LISTEN__POLL_MS) == BRUCE_OK) {
            remote_listen__poll(listen);
        }
        remote_listen__stop(listen);
    }
    remote__free(&listen->remote);
    memory__free(listen->heard);
    memory__free(listen->burst);
    memory__free(listen);
    return result;
}
