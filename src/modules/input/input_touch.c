#include "input_touch.h"

#include "sdkconfig.h"
#include <stdbool.h>

#if CONFIG_BRUCE_TOUCH_ENABLED

#include <string.h>

#include "input_common.h"
#include "input_hotkey.h"

#include "core_sdk/device.h"
#include "core_sdk/display.h"
#include "core_sdk/pubsub.h"
#include "sdkconfig.h"

/* The touch controller and the board I2C bus it shares with the PMIC are
 * owned exclusively by the device_bus process (see
 * modules/device_bus/) - this module never talks to either
 * directly. It just relays BRUCE_DEVICE_TOPIC_TOUCH messages onto the
 * normal input queue, the same way it would relay physical button presses. */
static bruce_pubsub_id_t s_touch_sub = BRUCE_PUBSUB_ID_INVALID;

/* Touch coordinates match the display at its default rotation; turns the
 * point by however far the display is rotated from that, the same way the
 * display maps its own pixels. */
static void input_touch__rotate(bruce_device_touch_message_t *touch) {
    int turns = (display__get_rotation() - CONFIG_BRUCE_DISPLAY_DEFAULT_ROTATION) & 3;
    bool swapped = CONFIG_BRUCE_DISPLAY_DEFAULT_ROTATION & 1;
    int32_t width = swapped ? CONFIG_BRUCE_DISPLAY_HEIGHT : CONFIG_BRUCE_DISPLAY_WIDTH;
    int32_t height = swapped ? CONFIG_BRUCE_DISPLAY_WIDTH : CONFIG_BRUCE_DISPLAY_HEIGHT;
    int32_t x = touch->x, y = touch->y;
    switch (turns) {
        case 1: touch->x = y; touch->y = width - 1 - x; break;
        case 2: touch->x = width - 1 - x; touch->y = height - 1 - y; break;
        case 3: touch->x = height - 1 - y; touch->y = x; break;
        default: break;
    }
}

/* Edge swipes: a touch that starts at an edge of the screen and moves away
 * from it runs the hotkey named for the direction the finger moved -
 * SWIPE_DOWN from the top, SWIPE_UP from the bottom, SWIPE_RIGHT from the
 * left and SWIPE_LEFT from the right - instead of reaching the app. Starting
 * at the edge keeps them apart from an app's own swipes and scrolling. The
 * edge band and the distance grow with the screen (a finger is the same
 * size on a dense panel), from 16 and 40 pixels. */
#define INPUT_TOUCH__EDGE_MIN_PX 16
#define INPUT_TOUCH__SWIPE_MIN_PX 40

typedef enum {
    INPUT_TOUCH__EDGE_NONE,
    INPUT_TOUCH__EDGE_TOP,
    INPUT_TOUCH__EDGE_BOTTOM,
    INPUT_TOUCH__EDGE_LEFT,
    INPUT_TOUCH__EDGE_RIGHT,
} input_touch__edge_t;

static input_touch__edge_t s_edge; /* The edge the current touch started at, until it fires. */
static bool s_swallow;             /* The swipe fired; the rest of this touch is not the app's. */
static int32_t s_edge_x, s_edge_y;

/* A swipe with held bindings ("1s SWIPE_UP") waits for the finger: lifting
 * it runs the longest binding whose time has passed (the plain swipe's
 * action before any), and still holding when the longest one's time comes
 * runs that one right away (input_touch__poll()). The time counts from the
 * moment the swipe was recognized. */
#define INPUT_TOUCH__MAX_TIERS 3
static input_hotkey__tier_t s_tiers[INPUT_TOUCH__MAX_TIERS];
static size_t s_tier_count;
static bool s_holding;
static uint64_t s_hold_start_ms;

static int32_t input_touch__short_side(void) {
    int32_t width = display__screen_width(), height = display__screen_height();
    return width < height ? width : height;
}

static input_touch__edge_t input_touch__edge_at(int32_t x, int32_t y) {
    int32_t band = input_touch__short_side() / 16;
    if (band < INPUT_TOUCH__EDGE_MIN_PX) band = INPUT_TOUCH__EDGE_MIN_PX;
    /* The top edge first: it is the one every touch board has (SWIPE_DOWN). */
    if (y < band) return INPUT_TOUCH__EDGE_TOP;
    if (y >= display__screen_height() - band) return INPUT_TOUCH__EDGE_BOTTOM;
    if (x < band) return INPUT_TOUCH__EDGE_LEFT;
    if (x >= display__screen_width() - band) return INPUT_TOUCH__EDGE_RIGHT;
    return INPUT_TOUCH__EDGE_NONE;
}

/* The hotkey a swipe away from `edge` by (dx, dy) runs; NULL until it is far enough. */
static const char *input_touch__swipe_name(input_touch__edge_t edge, int32_t dx, int32_t dy) {
    int32_t distance = input_touch__short_side() / 10;
    if (distance < INPUT_TOUCH__SWIPE_MIN_PX) distance = INPUT_TOUCH__SWIPE_MIN_PX;
    switch (edge) {
        case INPUT_TOUCH__EDGE_TOP: return dy >= distance ? "SWIPE_DOWN" : NULL;
        case INPUT_TOUCH__EDGE_BOTTOM: return -dy >= distance ? "SWIPE_UP" : NULL;
        case INPUT_TOUCH__EDGE_LEFT: return dx >= distance ? "SWIPE_RIGHT" : NULL;
        case INPUT_TOUCH__EDGE_RIGHT: return -dx >= distance ? "SWIPE_LEFT" : NULL;
        default: return NULL;
    }
}

/* Ends a held swipe: runs the longest binding held for, if it has an action. */
static void input_touch__end_hold(uint64_t now_ms) {
    if (!s_holding) return;
    s_holding = false;
    uint64_t held_ms = now_ms - s_hold_start_ms;
    size_t tier = 0;
    while (tier + 1 < s_tier_count && s_tiers[tier + 1].hold_ms <= held_ms) tier++;
    if (s_tiers[tier].action[0] != '\0') input_hotkey__run_action(s_tiers[tier].action);
}

/* True when the touch event is part of an edge swipe and must not reach the app. */
static bool input_touch__edge_swipe(const bruce_device_touch_message_t *touch) {
    if (touch->action == BRUCE_INPUT_RELEASE) input_touch__end_hold(input__now_ms());
    if (touch->action == BRUCE_INPUT_PRESS) {
        s_holding = false; /* A lost release: drop the old swipe's hold. */
        s_edge = input_touch__edge_at(touch->x, touch->y);
        s_swallow = false;
        s_edge_x = touch->x;
        s_edge_y = touch->y;
        return false;
    }
    bool swallowed = s_swallow;
    input_touch__edge_t edge = s_edge;
    if (touch->action == BRUCE_INPUT_RELEASE) {
        s_edge = INPUT_TOUCH__EDGE_NONE;
        s_swallow = false;
    }
    if (swallowed || edge == INPUT_TOUCH__EDGE_NONE) return swallowed;
    const char *name = input_touch__swipe_name(edge, touch->x - s_edge_x, touch->y - s_edge_y);
    if (name == NULL) return false;

    s_edge = INPUT_TOUCH__EDGE_NONE;
    s_tier_count = input_hotkey__find_tiers(name, s_tiers, INPUT_TOUCH__MAX_TIERS);
    if (s_tier_count == 1 && s_tiers[0].action[0] == '\0') return false;
    /* End the app's touch here, so it doesn't also scroll. */
    bruce_input_event_t release = {
        .type = BRUCE_INPUT_TOUCH, .action = BRUCE_INPUT_RELEASE, .code = BRUCE_INPUT_CODE_TOUCH,
        .x = (int16_t)touch->x, .y = (int16_t)touch->y,
    };
    (void)input__inject(&release);
    s_swallow = touch->action != BRUCE_INPUT_RELEASE;
    s_holding = true;
    s_hold_start_ms = input__now_ms();
    /* No held bindings, or the finger already lifted: the plain swipe, now. */
    if (s_tier_count == 1 || touch->action == BRUCE_INPUT_RELEASE) input_touch__end_hold(s_hold_start_ms);
    return true;
}

/* Touch keys below the screen: process preview, launcher, Back. They run
 * the same actions as the default Ctrl+Tab / Ctrl+Space hotkeys. */
static void input_touch__key_pressed(int32_t key) {
    if (key == 0) {
        input_hotkey__run_action("process preview");
    } else if (key == 1) {
        input_hotkey__run_action("launcher");
    } else if (key == 2) {
        input__emit(BRUCE_INPUT_BUTTON, BRUCE_INPUT_PRESS, BRUCE_INPUT_CODE_BACK, 1);
        input__emit(BRUCE_INPUT_BUTTON, BRUCE_INPUT_RELEASE, BRUCE_INPUT_CODE_BACK, 0);
    }
}

void input_touch__init(void) { (void)pubsub__subscribe(BRUCE_DEVICE_TOPIC_TOUCH, &s_touch_sub); }

void input_touch__poll(void) {
    if (s_touch_sub == BRUCE_PUBSUB_ID_INVALID) return;

    bruce_pubsub_message_t message;
    while (pubsub__read(s_touch_sub, &message, 0) == BRUCE_OK) {
        if (message.size != sizeof(bruce_device_touch_message_t)) continue;
        bruce_device_touch_message_t touch;
        memcpy(&touch, message.data, sizeof(touch));
        if (touch.key < 0) {
            input_touch__rotate(&touch);
            if (input_touch__edge_swipe(&touch)) continue;
            bruce_input_event_t event = {
                .type = BRUCE_INPUT_TOUCH,
                .action = touch.action,
                .code = BRUCE_INPUT_CODE_TOUCH,
                .x = (int16_t)touch.x,
                .y = (int16_t)touch.y,
            };
            (void)input__inject(&event);
        } else if (touch.action == BRUCE_INPUT_PRESS) {
            input_touch__key_pressed(touch.key);
        }
    }
    /* Still holding when the longest held binding's time comes. */
    if (s_holding && input__now_ms() - s_hold_start_ms >= s_tiers[s_tier_count - 1].hold_ms) {
        input_touch__end_hold(input__now_ms());
    }
}

#else

void input_touch__init(void) {}
void input_touch__poll(void) {}

#endif
