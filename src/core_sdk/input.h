#pragma once

#include <stdint.h>

#include "core_sdk/process.h"
#include "core_sdk/result.h"

/**
 * @brief Keyboard, button, touch, and encoder event queue.
 */

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BRUCE_INPUT_KEY,
    BRUCE_INPUT_BUTTON,
    BRUCE_INPUT_TOUCH,
    BRUCE_INPUT_ENCODER, /* A rotary encoder (Prev/Next) or a mouse wheel (Up/Down). */
    BRUCE_INPUT_CUSTOM,
    BRUCE_INPUT_MOUSE, /* A captured mouse's movement and buttons; see input__capture_mouse(). */
} bruce_input_type_t;

typedef enum {
    BRUCE_INPUT_PRESS,
    BRUCE_INPUT_RELEASE,
    BRUCE_INPUT_CHANGE,
} bruce_input_action_t;

/*
 * Common input codes.
 *
 * For BRUCE_INPUT_KEY events the code is normally the ASCII value of the
 * character (0x00-0x7F); Ctrl+letter uses its standard ASCII control code
 * (Ctrl+A = 0x01 through Ctrl+Z = 0x1A). Navigation and action codes are defined below so that
 * physical buttons and Fn-chord keyboard bindings can emit the same
 * semantic events.
 */
#define BRUCE_INPUT_CODE_UP 0x03B
#define BRUCE_INPUT_CODE_DOWN 0x02E
#define BRUCE_INPUT_CODE_LEFT 0x02C
#define BRUCE_INPUT_CODE_RIGHT 0x02F
#define BRUCE_INPUT_CODE_SELECT 0x00A
#define BRUCE_INPUT_CODE_BACK 0x060
#define BRUCE_INPUT_CODE_MENU 0x106
#define BRUCE_INPUT_CODE_HOME 0x107
#define BRUCE_INPUT_CODE_DELETE 0x108
#define BRUCE_INPUT_CODE_PREV 0x109
#define BRUCE_INPUT_CODE_NEXT 0x10A
#define BRUCE_INPUT_CODE_ZOOM_OUT 0x10B
#define BRUCE_INPUT_CODE_ZOOM_IN 0x10C
#define BRUCE_INPUT_CODE_PAGE_UP 0x10D
#define BRUCE_INPUT_CODE_PAGE_DOWN 0x10E
#define BRUCE_INPUT_CODE_BUTTON_A 0x200
#define BRUCE_INPUT_CODE_BUTTON_B 0x201
#define BRUCE_INPUT_CODE_BUTTON_C 0x202
#define BRUCE_INPUT_CODE_BUTTON_X 0x203
#define BRUCE_INPUT_CODE_BUTTON_Y 0x204
#define BRUCE_INPUT_CODE_BUTTON_L1 0x205
#define BRUCE_INPUT_CODE_BUTTON_R1 0x206
#define BRUCE_INPUT_CODE_BUTTON_L2 0x207
#define BRUCE_INPUT_CODE_BUTTON_R2 0x208
#define BRUCE_INPUT_CODE_BUTTON_START 0x209
#define BRUCE_INPUT_CODE_BUTTON_SELECT 0x20A
#define BRUCE_INPUT_CODE_BUTTON_THUMB_L 0x20B
#define BRUCE_INPUT_CODE_BUTTON_THUMB_R 0x20C
#define BRUCE_INPUT_CODE_GAMEPAD_AXIS_X 0x300
#define BRUCE_INPUT_CODE_GAMEPAD_AXIS_Y 0x301
#define BRUCE_INPUT_CODE_GAMEPAD_AXIS_RX 0x302
#define BRUCE_INPUT_CODE_GAMEPAD_AXIS_RY 0x303
#define BRUCE_INPUT_CODE_GAMEPAD_TRIGGER_L 0x304
#define BRUCE_INPUT_CODE_GAMEPAD_TRIGGER_R 0x305
#define BRUCE_INPUT_CODE_TOUCH 0x400
#define BRUCE_INPUT_CODE_MOUSE 0x401

/*
 * A gamepad (USB in Host mode, or Bluetooth) sends BRUCE_INPUT_BUTTON events:
 * PRESS/RELEASE of BUTTON_A..THUMB_R by their place on an Xbox gamepad, HOME
 * for the middle one, UP/DOWN/LEFT/RIGHT for the D-pad, and CHANGE for the
 * sticks (GAMEPAD_AXIS_*: `value` -127..127, right and down positive) and the
 * analog triggers (GAMEPAD_TRIGGER_*: 0..127, along with BUTTON_L2/R2).
 */

/* Modifiers held during a BRUCE_INPUT_KEY event, with the bits a USB keyboard
 * report uses: these are the left keys, and the right ones are << 4. `code`
 * already has Shift and Ctrl applied. A modifier on its own sends no event. */
#define BRUCE_INPUT_MOD_CTRL 0x01
#define BRUCE_INPUT_MOD_SHIFT 0x02
#define BRUCE_INPUT_MOD_ALT 0x04
#define BRUCE_INPUT_MOD_GUI 0x08

/*
 * BRUCE_INPUT_TOUCH events have `code` BRUCE_INPUT_CODE_TOUCH, which no key
 * uses, so apps that only compare codes never mistake a touch for a key. The
 * point is in `x`/`y` (panel pixel space, after any swap/mirror configured
 * for the board - see BRUCE_TOUCH_SWAP_XY/MIRROR_X/MIRROR_Y in Kconfig);
 * other event types leave them 0, but BRUCE_INPUT_MOUSE, where they are the
 * movement, and BRUCE_INPUT_KEY, where `x` is the modifiers held
 * (BRUCE_INPUT_MOD_*). BRUCE_INPUT_PRESS/RELEASE mark the start/end of a touch;
 * BRUCE_INPUT_CHANGE is emitted while it moves (a drag).
 */
typedef struct {
    bruce_input_type_t type;
    bruce_input_action_t action;
    int32_t code;
    int32_t value;
    /* A RELEASE stamped in the future means the button stays held until then. */
    uint64_t timestamp_ms;
    bruce_process_id_t source_process_id;
    /* Fills what was tail padding, so the struct keeps its size for already-built apps. */
    int16_t x, y;
} bruce_input_event_t;

/**
 * @brief Returns the next input event for the foreground app.
 *
 * `timeout_ms` controls blocking:
 *   - 0      : non-blocking; returns BRUCE_ERR_TIMEOUT immediately if no event
 *             is queued.
 *   - >0     : blocks up to the requested total elapsed milliseconds.
 *   - 0xFFFFFFFF (portMAX_DELAY equivalent) : block until an event arrives.
 *
 * Returns BRUCE_OK with *out_event filled, BRUCE_ERR_TIMEOUT if no event
 * arrived within the timeout, or BRUCE_ERR_NOT_FOREGROUND if the caller is not
 * the current foreground process. A blocked read is revoked immediately when its
 * foreground tenure ends; regaining foreground requires a new call. An
 * indefinite read is also interrupted by input deinitialization.
 *
 * Physical input is delivered only to the foreground process; background
 * processes must call process__foreground() or use input__inject() (which
 * requires the `input` permission).
 *
 * @param out_event Receives the popped event.
 * @param timeout_ms 0 for non-blocking, >0 to block up to that many milliseconds, or 0xFFFFFFFF to block indefinitely.
 */
bruce_result_t input__read(bruce_input_event_t *out_event, uint32_t timeout_ms);

/**
 * @brief Returns the next input event without waiting.
 *
 * It returns BRUCE_OK with *out_event filled, or BRUCE_ERR_TIMEOUT if no
 * event is available. It is equivalent to input__read(out_event, 0).
 *
 * Typical polling loop:
 *   bruce_input_event_t ev;
 *   while (input__poll(&ev) == BRUCE_OK) { ... handle ev ... }
 *
 * @param out_event Receives the popped event.
 */
static inline bruce_result_t input__poll(bruce_input_event_t *out_event) { return input__read(out_event, 0); }

/**
 * @brief Removes all queued input events.
 *
 * It is useful when switching screens so that stale presses do not affect
 * the new UI. Returns BRUCE_OK or BRUCE_ERR_NOT_FOREGROUND if the caller is
 * not the foreground process.
 */
bruce_result_t input__flush(void);

/**
 * @brief Returns the next queued event without removing it.
 *
 * Returns BRUCE_OK with *out_event filled, BRUCE_ERR_TIMEOUT if the queue
 * is empty, or BRUCE_ERR_NOT_FOREGROUND if the caller is not the foreground
 * process.
 *
 * @param out_event Receives the next queued event.
 */
bruce_result_t input__peek(bruce_input_event_t *out_event);

/**
 * @brief Waits for a press event.
 *
 * Returns BRUCE_OK with the event code in *out_code, BRUCE_ERR_TIMEOUT if
 * no press event arrived within the timeout, or BRUCE_ERR_NOT_FOREGROUND if
 * the caller is not the foreground process. Release and change events are
 * ignored.
 *
 * @param timeout_ms Maximum time to wait, in milliseconds.
 * @param out_code Receives the pressed event's code.
 */
bruce_result_t input__wait(uint32_t timeout_ms, int32_t *out_code);

/**
 * @brief Waits for `press` to be released and reports whether it was held at least `long_ms`.
 *
 * Judged by event timestamps, so a press replayed on release (a key with timed
 * binds) counts its real hold time. Returns true once held `long_ms` without a
 * release, and false if the caller loses the foreground.
 */
bool input__wait_long_press(const bruce_input_event_t *press, uint32_t long_ms);

/**
 * @brief Checks whether a press event for `code` is queued.
 *
 * If `consume` is true the first matching press event is removed from the
 * queue; if false the event is left in place. Returns true if a matching
 * press event exists, false otherwise. Always returns false for
 * non-foreground processes.
 *
 * This is the Core equivalent of the legacy `check(PrevPress)` /
 * `check(SelPress)` pattern used by the old Arduino loop code and JS
 * bindings.
 *
 * @param code Event code to test for, e.g. BRUCE_INPUT_CODE_SELECT.
 * @param consume If true, removes the matching event from the queue.
 */
bool input__check(int32_t code, bool consume);

/** @brief True if the device has a touchscreen, or a mouse is attached (BRUCE_INPUT_TOUCH events). */
bool input__has_touch(void);

/**
 * @brief True if the device has a touchscreen: size what is tapped for a
 * finger (taller rows, bigger buttons). A mouse alone points precisely, so
 * input__has_touch() is true with it but this is not.
 */
bool input__has_touchscreen(void);

/** @brief True if the device has a keyboard (letter and arrow keys), not just a few buttons. */
bool input__has_keyboard(void);

/** @brief True if the device has a rotary encoder (a PREV or NEXT press per detent). */
bool input__has_encoder(void);

/**
 * @brief Detents (PREV or NEXT presses) in one full turn of the encoder; 0
 * when there is none or its count isn't known.
 *
 * A detent is 360 / this many degrees, e.g. 15 for 24 a turn.
 */
uint16_t input__encoder_detents_per_turn(void);

typedef enum {
    BRUCE_INPUT_GESTURE_NONE,
    BRUCE_INPUT_GESTURE_TAP,
    BRUCE_INPUT_GESTURE_HOLD,
    BRUCE_INPUT_GESTURE_SWIPE_UP,
    BRUCE_INPUT_GESTURE_SWIPE_DOWN,
    BRUCE_INPUT_GESTURE_SWIPE_LEFT,
    BRUCE_INPUT_GESTURE_SWIPE_RIGHT,
} bruce_input_gesture_t;

typedef struct {
    int32_t x, y;   /* Where the touch started. */
    int32_t dx, dy; /* How far it has moved since. */
    uint64_t pressed_ms;
    bool down;
} bruce_input_touch_t;

/**
 * @brief Takes the mouse for the calling process, as a game does.
 *
 * While the process is in the foreground, a USB mouse shows no pointer and
 * sends BRUCE_INPUT_MOUSE events instead of touches and button presses:
 * action BRUCE_INPUT_CHANGE, code BRUCE_INPUT_CODE_MOUSE, `x`/`y` how far it
 * moved since the last one (right and down positive), `value` the buttons
 * held (bit 0 left, 1 right, 2 middle). One comes at most every 10-20 ms
 * while it moves, and at once when a button changes. The wheel still sends
 * Up/Down encoder events. Released when the process ends.
 *
 * @param capture true to take it, false to give it back.
 * @return BRUCE_ERR_INVALID_STATE outside a process.
 */
bruce_result_t input__capture_mouse(bool capture);

/**
 * @brief Tracks one finger across BRUCE_INPUT_TOUCH events.
 *
 * Feed it every touch event. It returns the finished gesture on release
 * (a swipe is named by the direction the finger moved) and NONE otherwise;
 * `touch` keeps the start point and the movement so far for live dragging.
 */
bruce_input_gesture_t input__touch_gesture(bruce_input_touch_t *touch, const bruce_input_event_t *event);

/**
 * @brief Adds an event to the input queue.
 *
 * It is used by input adapters (Bluetooth, GPIO, I2C, serial, ...) to feed
 * the same event pipeline as physical buttons and keyboard.
 *
 * Returns BRUCE_OK, BRUCE_ERR_PERMISSION if the caller lacks the `input`
 * permission, BRUCE_ERR_INVALID_ARGUMENT for a malformed event, or another
 * BRUCE_ERR_* value for internal failures.
 *
 * `event->timestamp_ms` and `event->source_process_id` are ignored by the
 * core; the core fills them in from the current time/process before
 * queuing.
 *
 * @param event Event to inject.
 * @permission input
 */
bruce_result_t input__inject(const bruce_input_event_t *event);

/**
 * @brief Presses and releases a button for the app in front, as the
 * device's own would: a BRUCE_INPUT_BUTTON press, then its release.
 *
 * @param code A BRUCE_INPUT_CODE_* value, e.g. from input__code_by_name().
 * @permission input
 */
bruce_result_t input__press(int32_t code);

/**
 * @brief A key's code by its name: UP, DOWN, LEFT, RIGHT, SELECT, BACK,
 * MENU, HOME, DELETE, PREV, NEXT, BTN_A ... BTN_THUMB_R, as hotkeys name
 * them; also OK and ENTER for SELECT, EXIT and ESC for BACK. Case is ignored.
 *
 * @return false when it names no key.
 */
bool input__code_by_name(const char *name, int32_t *out_code);

/** @brief A key's name, as input__code_by_name() takes it; NULL for none. */
const char *input__name_of_code(int32_t code);

/**
 * @brief Sends an input event to an app the caller shows with display__set_tiles().
 *
 * The app reads it as if it were in front, without coming there. Its input
 * ends with its tile. A touch is given in screen pixels, as it was read;
 * the app gets it relative to its tile, whose top left corner is 0, 0.
 *
 * Returns BRUCE_ERR_NOT_FOUND if the caller doesn't show the app. When too
 * many events are waiting, the oldest one is dropped to make room.
 *
 * @param process_id App to send it to.
 * @param event Event to send.
 */
bruce_result_t input__forward(bruce_process_id_t process_id, const bruce_input_event_t *event);

#ifdef __cplusplus
}
#endif
