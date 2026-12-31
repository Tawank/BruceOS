#include "input_buttons.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "input_common.h"
#include "input_hotkey.h"

#include "core_sdk/gpio.h"
#include "hal/hal_gpio.h"
#include "sdkconfig.h"

/* The pins of board.c's "buttons" device, by role. */
static const struct {
    const char *role;
    int32_t code;
} s_roles[] = {
    {"a",      BRUCE_INPUT_CODE_BUTTON_A},
    {"b",      BRUCE_INPUT_CODE_BUTTON_B},
    {"c",      BRUCE_INPUT_CODE_BUTTON_C},
    {"d",      BRUCE_INPUT_CODE_BUTTON_X}, /* core_sdk/input.h has no "D". */
    {"select", BRUCE_INPUT_CODE_SELECT  },
    {"esc",    BRUCE_INPUT_CODE_BACK    },
    {"prev",   BRUCE_INPUT_CODE_PREV    }, /* Nav buttons: a tap moves the */
    {"next",   BRUCE_INPUT_CODE_NEXT    }, /* selection up/down, like an encoder detent. */
};
#define INPUT__BUTTONS_MAX (sizeof(s_roles) / sizeof(s_roles[0]))

#define INPUT__MAX_TIERS 3

typedef struct {
    const hal_pin_t *pin;
    int32_t code;
    bool last_stable;
    bool pending;
    bool pending_level;
    uint64_t pending_since_ms;
    uint64_t press_start_ms;
    input_hotkey__tier_t tiers[INPUT__MAX_TIERS];
    size_t tier_count;
    bool fired;
    bool holding;
    int32_t held_code;
} input__button_t;

static input__button_t *s_buttons; /* One for each the board has. */
static size_t s_button_count;

static void input_buttons__fire(input__button_t *btn, size_t tier) {
    const char *action = btn->tiers[tier].action;
    btn->fired = true;
    if (action[0] == '\0') {
        btn->held_code = btn->code;
    } else if (!input_hotkey__resolve_bind(action, &btn->held_code)) {
        input_hotkey__run_action(action);
        return;
    }
    btn->holding = true;
    input__emit(BRUCE_INPUT_BUTTON, BRUCE_INPUT_PRESS, btn->held_code, 1);
}

static void input_buttons__release_at(input__button_t *btn, uint64_t timestamp_ms) {
    if (btn->holding) input__emit_at(BRUCE_INPUT_BUTTON, BRUCE_INPUT_RELEASE, btn->held_code, 0, timestamp_ms);
    btn->holding = false;
}

static size_t input_buttons__reached_tier(const input__button_t *btn, uint64_t held_ms) {
    size_t tier = 0;
    while (tier + 1 < btn->tier_count && btn->tiers[tier + 1].hold_ms <= held_ms) tier++;
    return tier;
}

static void input_buttons__on_press(input__button_t *btn, uint64_t now) {
    btn->press_start_ms = now;
    btn->fired = false;
    btn->tier_count = input_hotkey__find_tiers(input_hotkey__name_for_code(btn->code), btn->tiers, INPUT__MAX_TIERS);
    if (btn->tier_count == 1) input_buttons__fire(btn, 0);
}

static void input_buttons__on_hold(input__button_t *btn, uint64_t now) {
    if (btn->fired) return;
    size_t last = btn->tier_count - 1;
    if (input_buttons__reached_tier(btn, now - btn->press_start_ms) == last) input_buttons__fire(btn, last);
}

/* A deferred tap is replayed with its real hold time by stamping the release in the future. */
static void input_buttons__on_release(input__button_t *btn, uint64_t now) {
    if (btn->fired) {
        input_buttons__release_at(btn, 0);
        return;
    }
    uint64_t held_ms = now - btn->press_start_ms;
    input_buttons__fire(btn, input_buttons__reached_tier(btn, held_ms));
    input_buttons__release_at(btn, now + held_ms);
}

void input_buttons__init(void) {
    const hal_device_t *buttons = hal_device_find("buttons");
    if (buttons == NULL || buttons->pin_count == 0 || s_buttons != NULL) return;
    s_buttons = calloc(buttons->pin_count, sizeof(*s_buttons));
    if (s_buttons == NULL) return;
    for (size_t i = 0; i < INPUT__BUTTONS_MAX; ++i) {
        const hal_pin_t *pin = hal_device_pin(buttons, s_roles[i].role);
        if (pin == NULL || s_button_count == buttons->pin_count) continue;
        s_buttons[s_button_count++] = (input__button_t){.pin = pin, .code = s_roles[i].code};
        int gpio = hal_pin_soc_gpio(pin);
        if (gpio < 0) continue; /* The expander's driver set it up. */
        bruce_gpio_pull_t pull =
            (pin->flags & HAL_PIN_ACTIVE_LOW) != 0 ? BRUCE_GPIO_PULL_UP : BRUCE_GPIO_PULL_DOWN;
#if CONFIG_IDF_TARGET_ESP32
        /* GPIO34-39 are input-only pads with no internal pull resistors. */
        if (gpio >= 34) pull = BRUCE_GPIO_PULL_NONE;
#endif
        (void)gpio__configure(gpio, BRUCE_GPIO_MODE_INPUT, pull);
    }
}

void input_buttons__poll(void) {
    uint64_t now = input__now_ms();
    for (size_t i = 0; i < s_button_count; ++i) {
        input__button_t *btn = &s_buttons[i];
        bool pressed = false;
        (void)hal_pin_get(btn->pin, &pressed);

        if (pressed != btn->last_stable) {
            if (!btn->pending || btn->pending_level != pressed) {
                btn->pending = true;
                btn->pending_level = pressed;
                btn->pending_since_ms = now;
            } else if (now - btn->pending_since_ms >= INPUT__DEBOUNCE_MS) {
                btn->pending = false;
                btn->last_stable = pressed;

                if (pressed) {
                    input_buttons__on_press(btn, now);
                } else {
                    input_buttons__on_release(btn, now);
                }
            }
        } else {
            btn->pending = false;
            if (pressed) input_buttons__on_hold(btn, now);
        }
    }
}

bool input_buttons__busy(void) {
    for (size_t i = 0; i < s_button_count; ++i) {
        if (s_buttons[i].pending || s_buttons[i].last_stable) return true;
    }
    return false;
}
