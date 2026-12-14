#include "event_loop.h"

#include "core/pointer/pointer.h"
#include "core/process/process.h"
#include "core_sdk/input.h"
#include "core_sdk/permission.h"
#include "core_sdk/runtime.h"
#include "hal/hal.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include <stdint.h>
#include <stdlib.h>

#define EVENT_LOOP__QUEUE_LENGTH 16

static StaticSemaphore_t s_mutex_storage;
static SemaphoreHandle_t s_mutex;
static StaticQueue_t s_queue_storage;
static uint8_t s_queue_buffer[EVENT_LOOP__QUEUE_LENGTH * sizeof(bruce_input_event_t)];
static QueueHandle_t s_queue;
static bool s_initialized;
static bruce_process_id_t s_foreground_process_id; /* Gets the input. */
static bruce_process_id_t s_shown_process_id;      /* Its screen shows; see event_loop__foreground_changed(). */
static uint32_t s_foreground_epoch;                /* Counts changes of the shown process. */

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
    if (!event_loop__caller_is_shown_locked(caller)) {
        event_loop__unlock();
        return BRUCE_ERR_NOT_FOREGROUND;
    }
    uint32_t epoch = s_foreground_epoch;
    event_loop__unlock();

    for (;;) {
        if (process_registry__event_wake_clear(caller) != BRUCE_OK) { return BRUCE_ERR_NOT_FOREGROUND; }
        event_loop__lock();
        if (!s_initialized) {
            event_loop__unlock();
            return BRUCE_ERR_NOT_INITIALIZED;
        }
        if (!event_loop__caller_is_shown_locked(caller) || s_foreground_epoch != epoch) {
            event_loop__unlock();
            return BRUCE_ERR_NOT_FOREGROUND;
        }
        /* Under an overlay: no events until it closes. */
        BaseType_t received =
            event_loop__caller_is_foreground_locked(caller) ? xQueueReceive(s_queue, out_event, 0) : pdFAIL;
        event_loop__unlock();
        if (received == pdPASS) { return BRUCE_OK; }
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
    if (!event_loop__caller_is_shown_locked(caller)) {
        event_loop__unlock();
        return BRUCE_ERR_NOT_FOREGROUND;
    }
    /* The overlay's events aren't the app's to drop. */
    bruce_input_event_t event;
    while (event_loop__caller_is_foreground_locked(caller) && xQueueReceive(s_queue, &event, 0) == pdPASS) {}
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
    if (!event_loop__caller_is_shown_locked(caller)) {
        event_loop__unlock();
        return BRUCE_ERR_NOT_FOREGROUND;
    }
    BaseType_t received =
        event_loop__caller_is_foreground_locked(caller) ? xQueuePeek(s_queue, out_event, 0) : pdFAIL;
    event_loop__unlock();
    return received == pdPASS ? BRUCE_OK : BRUCE_ERR_TIMEOUT;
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

/* A mouse counts: its left button touches where it points (core/pointer). */
bool input__has_touch(void) {
#if CONFIG_BRUCE_TOUCH_ENABLED
    return true;
#else
    return pointer__attached();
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
    bruce_process_id_t owner = s_foreground_process_id;
    event_loop__unlock();
    process_registry__event_wake(owner);
    return sent == pdPASS ? BRUCE_OK : BRUCE_ERR_BUSY;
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
