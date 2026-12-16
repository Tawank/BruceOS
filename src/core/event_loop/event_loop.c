#include "event_loop.h"

#include "core/display/display.h"
#include "core/pointer/pointer.h"
#include "core/process/process.h"
#include "core_sdk/input.h"
#include "core_sdk/permission.h"
#include "core_sdk/runtime.h"
#include "hal/hal.h"
#include "hal/hal_encoder.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define EVENT_LOOP__QUEUE_LENGTH 16
#define EVENT_LOOP__FORWARD_LENGTH 8

static StaticSemaphore_t s_mutex_storage;
static SemaphoreHandle_t s_mutex;
static StaticQueue_t s_queue_storage;
static uint8_t s_queue_buffer[EVENT_LOOP__QUEUE_LENGTH * sizeof(bruce_input_event_t)];
static QueueHandle_t s_queue;
static bool s_initialized;
static bruce_process_id_t s_foreground_process_id; /* Gets the input. */
static bruce_process_id_t s_shown_process_id;      /* Its screen shows; see event_loop__foreground_changed(). */
static uint32_t s_foreground_epoch;                /* Counts changes of the shown process. */

/* Background apps that may read: shown in a window, or in a preview tile
 * that got an input__forward(). */
typedef struct {
    bruce_process_id_t process_id;
    uint32_t serial; /* Another one when its window is set anew, which ends its input__read(). */
    bool reading;    /* It has read since then. */
} event_loop__forward_target_t;

typedef struct {
    bruce_process_id_t process_id;
    bruce_input_event_t event;
} event_loop__forward_event_t;

static event_loop__forward_target_t s_forward_targets[BRUCE_DISPLAY_MAX_WINDOWS];
static size_t s_forward_target_count;
static uint32_t s_forward_serial;
static event_loop__forward_event_t s_forward_events[EVENT_LOOP__FORWARD_LENGTH]; /* Oldest first. */
static size_t s_forward_event_count;

static void event_loop__lock(void) { xSemaphoreTakeRecursive(s_mutex, portMAX_DELAY); }

static void event_loop__unlock(void) { xSemaphoreGiveRecursive(s_mutex); }

static uint64_t event_loop__now_ms(void) { return runtime__now(); }

static bool event_loop__caller_is_foreground_locked(bruce_process_id_t caller) {
    return caller != BRUCE_PROCESS_ID_INVALID && caller == s_foreground_process_id;
}

/* The foreground process, or the one shown under an overlay process, which
 * reads no events meanwhile. */
static bool event_loop__caller_is_shown_locked(bruce_process_id_t caller) {
    return event_loop__caller_is_foreground_locked(caller) ||
           (caller != BRUCE_PROCESS_ID_INVALID && caller == s_shown_process_id);
}

static event_loop__forward_target_t *event_loop__forward_target_locked(bruce_process_id_t process_id) {
    for (size_t i = 0; i < s_forward_target_count; ++i) {
        if (s_forward_targets[i].process_id == process_id) return &s_forward_targets[i];
    }
    return NULL;
}

static void event_loop__forward_stop_locked(void) {
    s_forward_target_count = 0;
    s_forward_event_count = 0;
}

static bool event_loop__forward_start_locked(bruce_process_id_t process_id) {
    if (s_forward_target_count == BRUCE_DISPLAY_MAX_WINDOWS) return false;
    s_forward_targets[s_forward_target_count++] =
        (event_loop__forward_target_t){.process_id = process_id, .serial = ++s_forward_serial};
    return true;
}

static void event_loop__forward_remove_locked(size_t index) {
    s_forward_event_count--;
    memmove(
        &s_forward_events[index],
        &s_forward_events[index + 1],
        (s_forward_event_count - index) * sizeof(s_forward_events[0])
    );
}

/* May the caller use input__read() and the like? */
static bool event_loop__caller_can_read_locked(bruce_process_id_t caller) {
    return event_loop__caller_is_shown_locked(caller) || event_loop__forward_target_locked(caller) != NULL;
}

/* The caller's next event. An app under an overlay gets none until the overlay closes. */
static bool event_loop__next_locked(bruce_process_id_t caller, bruce_input_event_t *out_event, bool remove) {
    if (event_loop__caller_is_foreground_locked(caller)) {
        return (remove ? xQueueReceive(s_queue, out_event, 0) : xQueuePeek(s_queue, out_event, 0)) == pdPASS;
    }
    for (size_t i = 0; i < s_forward_event_count; ++i) {
        if (s_forward_events[i].process_id != caller) continue;
        *out_event = s_forward_events[i].event;
        if (remove) event_loop__forward_remove_locked(i);
        return true;
    }
    return false;
}

bruce_result_t event_loop__init(void) {
    if (s_mutex == NULL) { s_mutex = xSemaphoreCreateRecursiveMutexStatic(&s_mutex_storage); }
    if (s_mutex == NULL) { return BRUCE_ERR_NO_MEMORY; }

    event_loop__lock();
    if (s_initialized) {
        event_loop__unlock();
        return BRUCE_OK;
    }

    s_queue = xQueueCreateStatic(
        EVENT_LOOP__QUEUE_LENGTH, sizeof(bruce_input_event_t), s_queue_buffer, &s_queue_storage
    );
    if (s_queue == NULL) {
        event_loop__unlock();
        return BRUCE_ERR_INTERNAL;
    }

    s_initialized = true;
    event_loop__unlock();
    return BRUCE_OK;
}

void event_loop__deinit(void) {
    if (s_mutex == NULL) { return; }
    event_loop__lock();
    if (!s_initialized) {
        event_loop__unlock();
        return;
    }

    s_initialized = false;
    bruce_process_id_t owner = s_foreground_process_id;
    s_foreground_process_id = BRUCE_PROCESS_ID_INVALID;
    s_shown_process_id = BRUCE_PROCESS_ID_INVALID;
    s_foreground_epoch++;
    event_loop__forward_stop_locked();
    event_loop__unlock();
    process_registry__event_wake(owner);
}

void event_loop__foreground_changed(bruce_process_id_t process_id, bruce_process_id_t shown_id) {
    if (s_mutex == NULL) {
        s_foreground_process_id = process_id;
        s_shown_process_id = shown_id;
        s_foreground_epoch++;
        return;
    }
    event_loop__lock();
    s_foreground_process_id = process_id;
    /* Only a change of the shown process makes readers redraw: the app
     * under an overlay keeps its screen while the overlay has the input. */
    if (s_shown_process_id != shown_id) {
        s_shown_process_id = shown_id;
        s_foreground_epoch++;
        event_loop__forward_stop_locked();
    }
    event_loop__unlock();
}

bruce_result_t input__read(bruce_input_event_t *out_event, uint32_t timeout_ms) {
    if (out_event == NULL) { return BRUCE_ERR_INVALID_ARGUMENT; }
    bruce_process_id_t caller = process__current_id();
    uint64_t start_ms = event_loop__now_ms();
    event_loop__lock();
    if (!s_initialized) {
        event_loop__unlock();
        return BRUCE_ERR_NOT_INITIALIZED;
    }
    if (!event_loop__caller_can_read_locked(caller)) {
        event_loop__unlock();
        return BRUCE_ERR_NOT_FOREGROUND;
    }
    uint32_t epoch = s_foreground_epoch;
    event_loop__forward_target_t *target = event_loop__forward_target_locked(caller);
    uint32_t serial = target != NULL ? target->serial : 0;
    if (target != NULL) target->reading = true;
    event_loop__unlock();

    for (;;) {
        if (process_registry__event_wake_clear(caller) != BRUCE_OK) { return BRUCE_ERR_NOT_FOREGROUND; }
        event_loop__lock();
        if (!s_initialized) {
            event_loop__unlock();
            return BRUCE_ERR_NOT_INITIALIZED;
        }
        target = event_loop__forward_target_locked(caller);
        if (!event_loop__caller_can_read_locked(caller) || s_foreground_epoch != epoch ||
            (target != NULL ? target->serial : 0) != serial) {
            event_loop__unlock();
            return BRUCE_ERR_NOT_FOREGROUND;
        }
        bool received = event_loop__next_locked(caller, out_event, true);
        event_loop__unlock();
        if (received) { return BRUCE_OK; }
        if (timeout_ms == 0) { return BRUCE_ERR_TIMEOUT; }
        uint32_t remaining = portMAX_DELAY;
        if (timeout_ms != portMAX_DELAY) {
            uint64_t elapsed = event_loop__now_ms() - start_ms;
            if (elapsed >= timeout_ms) { return BRUCE_ERR_TIMEOUT; }
            remaining = (uint32_t)(timeout_ms - elapsed);
        }
        (void)process_registry__event_wake_wait(caller, remaining);
    }
}

bruce_result_t input__flush(void) {
    bruce_process_id_t caller = process__current_id();
    event_loop__lock();
    if (!s_initialized) {
        event_loop__unlock();
        return BRUCE_ERR_NOT_INITIALIZED;
    }
    if (!event_loop__caller_can_read_locked(caller)) {
        event_loop__unlock();
        return BRUCE_ERR_NOT_FOREGROUND;
    }
    /* An app that only now notices its forwarded input keeps the event that
     * woke it: dialogs flush when they open. */
    event_loop__forward_target_t *target = event_loop__forward_target_locked(caller);
    bruce_input_event_t event;
    while ((target == NULL || target->reading) && event_loop__next_locked(caller, &event, true)) {}
    event_loop__unlock();
    return BRUCE_OK;
}

bruce_result_t input__peek(bruce_input_event_t *out_event) {
    if (out_event == NULL) { return BRUCE_ERR_INVALID_ARGUMENT; }
    bruce_process_id_t caller = process__current_id();
    event_loop__lock();
    if (!s_initialized) {
        event_loop__unlock();
        return BRUCE_ERR_NOT_INITIALIZED;
    }
    if (!event_loop__caller_can_read_locked(caller)) {
        event_loop__unlock();
        return BRUCE_ERR_NOT_FOREGROUND;
    }
    bool received = event_loop__next_locked(caller, out_event, false);
    event_loop__unlock();
    return received ? BRUCE_OK : BRUCE_ERR_TIMEOUT;
}

bruce_result_t input__wait(uint32_t timeout_ms, int32_t *out_code) {
    if (out_code == NULL) { return BRUCE_ERR_INVALID_ARGUMENT; }
    uint64_t start_ms = event_loop__now_ms();
    for (;;) {
        uint32_t remaining;
        if (timeout_ms == portMAX_DELAY) {
            remaining = portMAX_DELAY;
        } else {
            uint64_t elapsed_ms = event_loop__now_ms() - start_ms;
            remaining = elapsed_ms >= timeout_ms ? 0 : (uint32_t)(timeout_ms - elapsed_ms);
        }

        bruce_input_event_t event;
        bruce_result_t result = input__read(&event, remaining);
        if (result != BRUCE_OK) { return result; }
        if (event.action == BRUCE_INPUT_PRESS) {
            *out_code = event.code;
            return BRUCE_OK;
        }
    }
}

bool input__wait_long_press(const bruce_input_event_t *press, uint32_t long_ms) {
    if (press == NULL) { return false; }
    uint64_t long_at = press->timestamp_ms + long_ms;
    for (;;) {
        if (event_loop__now_ms() >= long_at) { return true; }
        bruce_input_event_t event;
        bruce_result_t result = input__read(&event, 20);
        if (result == BRUCE_ERR_TIMEOUT) { continue; }
        if (result != BRUCE_OK) { return false; }
        if (event.action == BRUCE_INPUT_RELEASE && event.code == press->code) {
            return event.timestamp_ms >= long_at;
        }
    }
}

bool input__has_keyboard(void) {
#if CONFIG_BRUCE_KEYBOARD_NONE
    return false;
#else
    return true;
#endif
}

bool input__has_encoder(void) { return hal_device_first(HAL_CLASS_ENCODER) != NULL; }

uint16_t input__encoder_detents_per_turn(void) {
    return hal_encoder_detents_per_turn(hal_device_first(HAL_CLASS_ENCODER));
}

/* A mouse counts: its left button touches where it points (core/pointer). */
bool input__has_touch(void) {
#if CONFIG_BRUCE_TOUCH_ENABLED
    return true;
#else
    return pointer__attached();
#endif
}

bool input__has_touchscreen(void) {
#if CONFIG_BRUCE_TOUCH_ENABLED
    return true;
#else
    return false;
#endif
}

_Static_assert(sizeof(bruce_input_event_t) == 32, "bruce_input_event_t size is part of the app ABI");

#define INPUT__SWIPE_PX 30
#define INPUT__HOLD_MS 500u

bruce_input_gesture_t input__touch_gesture(bruce_input_touch_t *touch, const bruce_input_event_t *event) {
    if (touch == NULL || event == NULL || event->type != BRUCE_INPUT_TOUCH) return BRUCE_INPUT_GESTURE_NONE;
    if (event->action == BRUCE_INPUT_PRESS) {
        *touch = (bruce_input_touch_t){event->x, event->y, 0, 0, event->timestamp_ms, true};
        return BRUCE_INPUT_GESTURE_NONE;
    }
    if (!touch->down) return BRUCE_INPUT_GESTURE_NONE;
    touch->dx = event->x - touch->x;
    touch->dy = event->y - touch->y;
    if (event->action != BRUCE_INPUT_RELEASE) return BRUCE_INPUT_GESTURE_NONE;
    touch->down = false;
    int32_t ax = abs(touch->dx), ay = abs(touch->dy);
    if (ax > INPUT__SWIPE_PX || ay > INPUT__SWIPE_PX) {
        if (ay >= ax) return touch->dy < 0 ? BRUCE_INPUT_GESTURE_SWIPE_UP : BRUCE_INPUT_GESTURE_SWIPE_DOWN;
        return touch->dx < 0 ? BRUCE_INPUT_GESTURE_SWIPE_LEFT : BRUCE_INPUT_GESTURE_SWIPE_RIGHT;
    }
    if (event->timestamp_ms - touch->pressed_ms >= INPUT__HOLD_MS) return BRUCE_INPUT_GESTURE_HOLD;
    return BRUCE_INPUT_GESTURE_TAP;
}

bool input__check(int32_t code, bool consume) {
    bruce_process_id_t caller = process__current_id();
    event_loop__lock();
    event_loop__forward_target_t *target = event_loop__forward_target_locked(caller);
    if (target != NULL) {
        target->reading = true;
        bool found = false;
        for (size_t i = 0; i < s_forward_event_count && !found; ++i) {
            const event_loop__forward_event_t *entry = &s_forward_events[i];
            found = entry->process_id == caller && entry->event.action == BRUCE_INPUT_PRESS &&
                    entry->event.code == code;
            if (found && consume) event_loop__forward_remove_locked(i);
        }
        event_loop__unlock();
        return found;
    }
    if (!s_initialized || !event_loop__caller_is_foreground_locked(caller)) {
        event_loop__unlock();
        return false;
    }

    UBaseType_t count = uxQueueMessagesWaiting(s_queue);
    if (count == 0 || count > EVENT_LOOP__QUEUE_LENGTH) {
        event_loop__unlock();
        return false;
    }

    bruce_input_event_t events[EVENT_LOOP__QUEUE_LENGTH];
    for (UBaseType_t i = 0; i < count; ++i) { (void)xQueueReceive(s_queue, &events[i], 0); }

    bool found = false;
    UBaseType_t found_index = 0;
    for (UBaseType_t i = 0; i < count; ++i) {
        if (events[i].action == BRUCE_INPUT_PRESS && events[i].code == code) {
            found = true;
            found_index = i;
            break;
        }
    }

    for (UBaseType_t i = count; i-- > 0;) {
        if (found && consume && i == found_index) { continue; }
        (void)xQueueSendToFront(s_queue, &events[i], 0);
    }

    event_loop__unlock();
    return found;
}

static volatile bool s_input_blocked;

void event_loop__set_input_blocked(bool blocked) { s_input_blocked = blocked; }

static volatile uint64_t s_last_input_ms;

uint64_t event_loop__last_input_ms(void) { return s_last_input_ms; }

void event_loop__note_input(void) { s_last_input_ms = event_loop__now_ms(); }

bruce_result_t input__inject(const bruce_input_event_t *event) {
    if (event == NULL) { return BRUCE_ERR_INVALID_ARGUMENT; }
    if (event->type != BRUCE_INPUT_KEY && event->type != BRUCE_INPUT_BUTTON &&
        event->type != BRUCE_INPUT_TOUCH && event->type != BRUCE_INPUT_ENCODER &&
        event->type != BRUCE_INPUT_CUSTOM && event->type != BRUCE_INPUT_MOUSE) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (event->action != BRUCE_INPUT_PRESS && event->action != BRUCE_INPUT_RELEASE &&
        event->action != BRUCE_INPUT_CHANGE) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_INPUT);
    if (permission != BRUCE_OK) { return permission; }
    if (s_input_blocked) { return BRUCE_OK; }
    s_last_input_ms = event_loop__now_ms();

    bruce_input_event_t queued_event = *event;
    if (queued_event.timestamp_ms == 0) queued_event.timestamp_ms = event_loop__now_ms();
    queued_event.source_process_id = process__current_id();

    event_loop__lock();
    if (!s_initialized) {
        event_loop__unlock();
        return BRUCE_ERR_NOT_INITIALIZED;
    }
    BaseType_t sent = xQueueSend(s_queue, &queued_event, 0);
    if (sent != pdPASS) {
        /* Full: drop the oldest event, not this one. A reader that consumes
         * only some events (input__check() leaves every other key, release
         * and change queued) would otherwise fill the queue with stale ones
         * and never see another press. */
        bruce_input_event_t oldest;
        (void)xQueueReceive(s_queue, &oldest, 0);
        sent = xQueueSend(s_queue, &queued_event, 0);
    }
    bruce_process_id_t owner = s_foreground_process_id;
    event_loop__unlock();
    process_registry__event_wake(owner);
    return sent == pdPASS ? BRUCE_OK : BRUCE_ERR_BUSY;
}

void event_loop__forward_end(bruce_process_id_t process_id) {
    event_loop__lock();
    size_t kept = 0;
    for (size_t i = 0; i < s_forward_target_count; ++i) {
        if (s_forward_targets[i].process_id != process_id) s_forward_targets[kept++] = s_forward_targets[i];
    }
    s_forward_target_count = kept;
    for (size_t e = s_forward_event_count; e-- > 0;) {
        if (s_forward_events[e].process_id == process_id) event_loop__forward_remove_locked(e);
    }
    event_loop__unlock();
}

void event_loop__forward_set(
    const bruce_process_id_t *keep, size_t keep_count, const bruce_process_id_t *start, size_t start_count
) {
    bruce_process_id_t wake[BRUCE_DISPLAY_MAX_WINDOWS];
    size_t wake_count = 0;
    event_loop__lock();
    size_t kept = 0;
    for (size_t i = 0; i < s_forward_target_count; ++i) {
        event_loop__forward_target_t target = s_forward_targets[i];
        bool keeps = false;
        for (size_t k = 0; k < keep_count && !keeps; ++k) keeps = keep[k] == target.process_id;
        if (keeps) {
            s_forward_targets[kept++] = target;
            continue;
        }
        wake[wake_count++] = target.process_id;
        for (size_t e = s_forward_event_count; e-- > 0;) {
            if (s_forward_events[e].process_id == target.process_id) event_loop__forward_remove_locked(e);
        }
    }
    s_forward_target_count = kept;
    for (size_t i = 0; i < start_count; ++i) (void)event_loop__forward_start_locked(start[i]);
    event_loop__unlock();
    /* Their blocked reads end, so they see the change. */
    for (size_t i = 0; i < wake_count; ++i) process_registry__event_wake(wake[i]);
}

bruce_result_t input__forward(bruce_process_id_t process_id, const bruce_input_event_t *event) {
    if (event == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_input_event_t local = *event;
    if (!display__screen_to_tile(
            process_id, event->type == BRUCE_INPUT_TOUCH ? &local.x : NULL,
            event->type == BRUCE_INPUT_TOUCH ? &local.y : NULL
        )) {
        return BRUCE_ERR_NOT_FOUND;
    }

    bruce_result_t result = BRUCE_OK;
    event_loop__lock();
    if (event_loop__forward_target_locked(process_id) == NULL && !event_loop__forward_start_locked(process_id)) {
        event_loop__unlock();
        return BRUCE_ERR_BUSY;
    }
    bool moved = local.type == BRUCE_INPUT_TOUCH && local.action == BRUCE_INPUT_CHANGE;
    event_loop__forward_event_t *last =
        s_forward_event_count > 0 ? &s_forward_events[s_forward_event_count - 1] : NULL;
    if (moved && last != NULL && last->process_id == process_id && last->event.type == BRUCE_INPUT_TOUCH &&
        last->event.action == BRUCE_INPUT_CHANGE) {
        /* A busy app needs only where the finger is now, and a drag must not push out its release. */
        last->event = local;
    } else {
        if (s_forward_event_count == EVENT_LOOP__FORWARD_LENGTH) {
            /* Full: drop this app's oldest event (or the oldest at all), not
             * the new one -- see input__inject(). */
            size_t oldest = 0;
            while (oldest < s_forward_event_count && s_forward_events[oldest].process_id != process_id) ++oldest;
            event_loop__forward_remove_locked(oldest < s_forward_event_count ? oldest : 0);
        }
        s_forward_events[s_forward_event_count++] = (event_loop__forward_event_t){process_id, local};
    }
    event_loop__unlock();
    process_registry__event_wake(process_id);
    return result;
}

bool event_loop__forwarded(bruce_process_id_t process_id, bool *out_reading) {
    event_loop__lock();
    const event_loop__forward_target_t *target = event_loop__forward_target_locked(process_id);
    bool forwarded = target != NULL;
    *out_reading = forwarded && target->reading;
    event_loop__unlock();
    return forwarded;
}

/* The process that captured the mouse; it has it while in the foreground. */
static bruce_process_id_t s_mouse_owner = BRUCE_PROCESS_ID_INVALID;
static bruce_resource_id_t s_mouse_resource = BRUCE_RESOURCE_ID_INVALID;
static portMUX_TYPE s_mouse_lock = portMUX_INITIALIZER_UNLOCKED;

/* Its process ended; a later owner's capture stays. */
static void event_loop__mouse_cleanup(void *context) {
    bruce_process_id_t process = (bruce_process_id_t)(intptr_t)context;
    portENTER_CRITICAL(&s_mouse_lock);
    if (s_mouse_owner == process) {
        s_mouse_owner = BRUCE_PROCESS_ID_INVALID;
        s_mouse_resource = BRUCE_RESOURCE_ID_INVALID;
    }
    portEXIT_CRITICAL(&s_mouse_lock);
}

bruce_result_t input__capture_mouse(bool capture) {
    bruce_process_id_t self = process__current_id();
    if (self == BRUCE_PROCESS_ID_INVALID) return BRUCE_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_mouse_lock);
    bool owner = s_mouse_owner == self;
    bruce_resource_id_t resource = owner ? s_mouse_resource : BRUCE_RESOURCE_ID_INVALID;
    if (!capture && owner) {
        s_mouse_owner = BRUCE_PROCESS_ID_INVALID;
        s_mouse_resource = BRUCE_RESOURCE_ID_INVALID;
    }
    portEXIT_CRITICAL(&s_mouse_lock);
    if (!capture) {
        if (resource != BRUCE_RESOURCE_ID_INVALID) (void)process_registry__resource_release(resource);
        return BRUCE_OK;
    }
    if (owner) return BRUCE_OK;
    resource = process_registry__resource_register(event_loop__mouse_cleanup, (void *)(intptr_t)self);
    if (resource == BRUCE_RESOURCE_ID_INVALID) return BRUCE_ERR_NO_MEMORY;
    portENTER_CRITICAL(&s_mouse_lock);
    s_mouse_owner = self;
    s_mouse_resource = resource;
    portEXIT_CRITICAL(&s_mouse_lock);
    return BRUCE_OK;
}

bool event_loop__mouse_captured(void) {
    portENTER_CRITICAL(&s_mouse_lock);
    bool captured = s_mouse_owner != BRUCE_PROCESS_ID_INVALID && s_mouse_owner == s_foreground_process_id;
    portEXIT_CRITICAL(&s_mouse_lock);
    return captured;
}

/* ---- Keys by name: hotkeys' "bind", the shell's emit, remote listen ---- */

typedef struct {
    const char *name;
    int32_t code;
} event_loop__key_name_t;

/* A key's name -> its code. Order matters only for input__name_of_code(),
 * which returns the first match. */
static const event_loop__key_name_t s_canonical_codes[] = {
    {"UP",           BRUCE_INPUT_CODE_UP          },
    {"DOWN",         BRUCE_INPUT_CODE_DOWN        },
    {"LEFT",         BRUCE_INPUT_CODE_LEFT        },
    {"RIGHT",        BRUCE_INPUT_CODE_RIGHT       },
    {"SELECT",       BRUCE_INPUT_CODE_SELECT      },
    {"BACK",         BRUCE_INPUT_CODE_BACK        },
    {"MENU",         BRUCE_INPUT_CODE_MENU        },
    {"HOME",         BRUCE_INPUT_CODE_HOME        },
    {"DELETE",       BRUCE_INPUT_CODE_DELETE      },
    {"PREV",         BRUCE_INPUT_CODE_PREV        },
    {"NEXT",         BRUCE_INPUT_CODE_NEXT        },
    {"BTN_A",        BRUCE_INPUT_CODE_BUTTON_A    },
    {"BTN_B",        BRUCE_INPUT_CODE_BUTTON_B    },
    {"BTN_C",        BRUCE_INPUT_CODE_BUTTON_C    },
    {"BTN_X",        BRUCE_INPUT_CODE_BUTTON_X    },
    {"BTN_Y",        BRUCE_INPUT_CODE_BUTTON_Y    },
    {"BTN_L1",       BRUCE_INPUT_CODE_BUTTON_L1   },
    {"BTN_R1",       BRUCE_INPUT_CODE_BUTTON_R1   },
    {"BTN_L2",       BRUCE_INPUT_CODE_BUTTON_L2   },
    {"BTN_R2",       BRUCE_INPUT_CODE_BUTTON_R2   },
    {"BTN_START",    BRUCE_INPUT_CODE_BUTTON_START},
    {"BTN_SELECT",   BRUCE_INPUT_CODE_BUTTON_SELECT},
    {"BTN_THUMB_L",  BRUCE_INPUT_CODE_BUTTON_THUMB_L},
    {"BTN_THUMB_R",  BRUCE_INPUT_CODE_BUTTON_THUMB_R},
};

/* A remote's or a keyboard's names for them. */
static const struct {
    const char *alias;
    const char *name;
} s_key_aliases[] = {
    {"OK", "SELECT"}, {"ENTER", "SELECT"}, {"EXIT", "BACK"}, {"ESC", "BACK"},
};

bool input__code_by_name(const char *name, int32_t *out_code) {
    if (name == NULL || out_code == NULL) return false;
    for (size_t i = 0; i < sizeof(s_key_aliases) / sizeof(s_key_aliases[0]); ++i) {
        if (strcasecmp(s_key_aliases[i].alias, name) == 0) name = s_key_aliases[i].name;
    }
    for (size_t i = 0; i < sizeof(s_canonical_codes) / sizeof(s_canonical_codes[0]); ++i) {
        if (strcasecmp(s_canonical_codes[i].name, name) == 0) {
            *out_code = s_canonical_codes[i].code;
            return true;
        }
    }
    return false;
}

const char *input__name_of_code(int32_t code) {
    for (size_t i = 0; i < sizeof(s_canonical_codes) / sizeof(s_canonical_codes[0]); ++i) {
        if (s_canonical_codes[i].code == code) return s_canonical_codes[i].name;
    }
    return NULL;
}

bruce_result_t input__press(int32_t code) {
    bruce_input_event_t event = {.type = BRUCE_INPUT_BUTTON, .action = BRUCE_INPUT_PRESS, .code = code, .value = 1};
    bruce_result_t result = input__inject(&event);
    if (result != BRUCE_OK) return result;
    event.action = BRUCE_INPUT_RELEASE;
    event.value = 0;
    return input__inject(&event);
}
