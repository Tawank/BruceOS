#include "input_keyboard.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "input_common.h"
#include "input_hotkey.h"

#include "core_sdk/config.h"
#include "hal/hal_keypad.h"

#include "esp_log.h"
#include "sdkconfig.h"

#define TAG "bruce_input_kb"

#if !CONFIG_BRUCE_KEYBOARD_NONE

#define INPUT__KB_HOTKEY_NONE BRUCE_CONFIG_HOTKEY_MAX_COUNT

#if CONFIG_BRUCE_KEYBOARD_LAYOUT_TDECK
#define INPUT__KB_COLS 10
#define INPUT__KB_ROWS 4
/* The microphone key is Esc/Back. */
#define INPUT__KB_IS_ESC(x, y) ((y) == 3 && (x) == 6)

static const char *const s_kb_normal[INPUT__KB_ROWS][INPUT__KB_COLS] = {
    {"q",   "w", "e", "r", "t", "y",     "u", "i",     "o",  "p"    },
    {"a",   "s", "d", "f", "g", "h",     "j", "k",     "l",  "del"  },
    {"alt", "z", "x", "c", "v", "b",     "n", "m",     "$",  "enter"},
    {"",    "",  "",  "",  "",  "shift", "`", "space", "fn", "shift"},
};

static const char *const s_kb_shifted[INPUT__KB_ROWS][INPUT__KB_COLS] = {
    {"Q",   "W", "E", "R", "T", "Y",     "U", "I",     "O",  "P"    },
    {"A",   "S", "D", "F", "G", "H",     "J", "K",     "L",  "del"  },
    {"alt", "Z", "X", "C", "V", "B",     "N", "M",     "$",  "enter"},
    {"",    "",  "",  "",  "",  "shift", "`", "space", "fn", "shift"},
};

/* Alt types the symbol printed on the key. */
#define INPUT__KB_HAS_SYMBOLS 1
static const char *const s_kb_symbols[INPUT__KB_ROWS][INPUT__KB_COLS] = {
    {"#",   "1", "2", "3", "(", ")",     "_", "-",     "+",  "@"    },
    {"*",   "4", "5", "6", "/", ":",     ";", "'",     "\"", "del" },
    {"alt", "7", "8", "9", "?", "!",     ",", ".",     "",   "enter"},
    {"",    "",  "",  "",  "",  "shift", "0", "space", "fn", "shift"},
};
#else
#define INPUT__KB_COLS 14
#define INPUT__KB_ROWS 4
#define INPUT__KB_IS_ESC(x, y) ((y) == 0 && (x) == 0)

/* Visual layout (row 0 is the top `123... row). */
static const char *const s_kb_normal[INPUT__KB_ROWS][INPUT__KB_COLS] = {
    {"`",    "1",     "2",   "3", "4", "5", "6", "7", "8", "9", "0", "-", "=", "del"  },
    {"tab",  "q",     "w",   "e", "r", "t", "y", "u", "i", "o", "p", "[", "]", "\\"   },
    {"fn",   "shift", "a",   "s", "d", "f", "g", "h", "j", "k", "l", ";", "'", "enter"},
    {"ctrl", "opt",   "alt", "z", "x", "c", "v", "b", "n", "m", ",", ".", "/", "space"},
};

static const char *const s_kb_shifted[INPUT__KB_ROWS][INPUT__KB_COLS] = {
    {"~",    "!",     "@",   "#", "$", "%", "^", "&", "*", "(", ")", "_", "+",  "del"  },
    {"tab",  "Q",     "W",   "E", "R", "T", "Y", "U", "I", "O", "P", "{", "}",  "|"    },
    {"fn",   "shift", "A",   "S", "D", "F", "G", "H", "J", "K", "L", ":", "\"", "enter"},
    {"ctrl", "opt",   "alt", "Z", "X", "C", "V", "B", "N", "M", "<", ">", "?",  "space"},
};
#endif

static bool s_kb_prev_pressed[INPUT__KB_ROWS][INPUT__KB_COLS];
static bool s_kb_hotkey_consumed[INPUT__KB_ROWS][INPUT__KB_COLS];
static bool s_kb_hold_pending[INPUT__KB_ROWS][INPUT__KB_COLS];
static bool s_kb_hold_fired[INPUT__KB_ROWS][INPUT__KB_COLS];
static uint64_t s_kb_last_event_ms[INPUT__KB_ROWS][INPUT__KB_COLS];
static uint64_t s_kb_press_start_ms[INPUT__KB_ROWS][INPUT__KB_COLS];
static uint32_t s_kb_hold_ms[INPUT__KB_ROWS][INPUT__KB_COLS];
static uint8_t s_kb_hold_hotkey[INPUT__KB_ROWS][INPUT__KB_COLS];
static char s_kb_hotkey_actions[BRUCE_CONFIG_HOTKEY_MAX_COUNT][BRUCE_CONFIG_HOTKEY_ACTION_MAX_LEN + 1];
static bool s_kb_fn_held;
static bool s_kb_shift_held;
static bool s_kb_ctrl_held;
static bool s_kb_alt_held;
static bool s_kb_opt_held;

static bool s_kb_initialized;

/* The keys held now, by the keypad's events. */
static bool s_kb_held[INPUT__KB_ROWS][INPUT__KB_COLS];

static void input__kb_scan(void) {
    const hal_device_t *keypad = hal_device_first(HAL_CLASS_KEYPAD);
    hal_keypad_event_t event;
    while (hal_keypad_next_event(keypad, &event) == BRUCE_OK) {
#if CONFIG_BRUCE_KEYBOARD_LAYOUT_TDECK
        int x = INPUT__KB_COLS - 1 - event.col;
        int y = event.row;
#else
        int x = event.row * 2 + (event.col > 3 ? 1 : 0);
        int y = event.col % 4;
        if (event.col >= 8) continue;
#endif
        if (x >= 0 && x < INPUT__KB_COLS && y < INPUT__KB_ROWS) s_kb_held[y][x] = event.pressed;
    }
}

static int32_t input__kb_char_code(const char *label) {
    if (label == NULL) { return 0; }
    if (strcmp(label, "space") == 0) { return ' '; }
    if (strcmp(label, "enter") == 0) { return '\n'; }
    if (strcmp(label, "tab") == 0) { return '\t'; }
    if (strcmp(label, "del") == 0) { return '\b'; }
    if (label[0] != '\0' && label[1] == '\0') { return (int32_t)(unsigned char)label[0]; }
    return 0;
}

static const char *input__kb_label(int x, int y) {
#ifdef INPUT__KB_HAS_SYMBOLS
    if (s_kb_alt_held) return s_kb_symbols[y][x];
#endif
    return s_kb_shift_held ? s_kb_shifted[y][x] : s_kb_normal[y][x];
}

static void input__kb_emit(bruce_input_action_t action, int32_t code, int32_t value) {
    int16_t modifiers = (s_kb_ctrl_held ? BRUCE_INPUT_MOD_CTRL : 0) | (s_kb_shift_held ? BRUCE_INPUT_MOD_SHIFT : 0) |
                        (s_kb_opt_held ? BRUCE_INPUT_MOD_GUI : 0);
#ifndef INPUT__KB_HAS_SYMBOLS /* There Alt only picks the symbol. */
    if (s_kb_alt_held) modifiers |= BRUCE_INPUT_MOD_ALT;
#endif
    const bruce_input_event_t event = {
        .type = BRUCE_INPUT_KEY, .action = action, .code = code, .value = value, .x = modifiers,
    };
    (void)input__inject(&event);
}

static bool input__kb_is_modifier(int x, int y) {
    const char *label = s_kb_normal[y][x];
    return strcmp(label, "fn") == 0 || strcmp(label, "shift") == 0 || strcmp(label, "ctrl") == 0 ||
           strcmp(label, "alt") == 0;
}

static void input__kb_update_modifiers(const bool pressed[INPUT__KB_ROWS][INPUT__KB_COLS]) {
    s_kb_fn_held = false;
    s_kb_shift_held = false;
    s_kb_ctrl_held = false;
    s_kb_alt_held = false;
    s_kb_opt_held = false;

    for (int y = 0; y < INPUT__KB_ROWS; ++y) {
        for (int x = 0; x < INPUT__KB_COLS; ++x) {
            if (!pressed[y][x]) { continue; }

            const char *label = s_kb_normal[y][x];
            if (strcmp(label, "fn") == 0) {
                s_kb_fn_held = true;
            } else if (strcmp(label, "shift") == 0) {
                s_kb_shift_held = true;
            } else if (strcmp(label, "ctrl") == 0) {
                s_kb_ctrl_held = true;
            } else if (strcmp(label, "alt") == 0) {
                s_kb_alt_held = true;
            } else if (strcmp(label, "opt") == 0) {
                s_kb_opt_held = true;
            }
        }
    }
}

/* Decode an Fn+key chord into a semantic navigation code.  Returns 0 if none. */
static int32_t input__kb_decode_fn_nav(int x, int y) {
#if CONFIG_BRUCE_KEYBOARD_LAYOUT_TDECK
    /* Sym + W/A/S/D move, Sym + del deletes, Sym + I/O ("-"/"+") zoom. */
    if (y == 0 && x == 1) { return BRUCE_INPUT_CODE_UP; }
    if (y == 1 && x == 1) { return BRUCE_INPUT_CODE_DOWN; }
    if (y == 1 && x == 0) { return BRUCE_INPUT_CODE_LEFT; }
    if (y == 1 && x == 2) { return BRUCE_INPUT_CODE_RIGHT; }
    if (y == 1 && x == 9) { return BRUCE_INPUT_CODE_DELETE; }
    if (y == 0 && x == 7) { return BRUCE_INPUT_CODE_ZOOM_OUT; }
    if (y == 0 && x == 8) { return BRUCE_INPUT_CODE_ZOOM_IN; }
    return 0;
#endif
    /* Cardputer captured bindings:
     *   NavUp    : Fn + ;   (row 2, col 11)
     *   NavDown  : Fn + .   (row 3, col 11)
     *   NavLeft  : Fn + ,   (row 3, col 10)
     *   NavRight : Fn + /   (row 3, col 12)
     *   Back/Esc : Fn + 1   (row 0, col 1)
     *   Delete   : Fn + del (row 0, col 13)
     *   ZoomOut  : Fn + -   (row 0, col 11)
     *   ZoomIn   : Fn + =   (row 0, col 12; also this key's shifted "+" --
     *                        Fn ignores shift, see the caller, so Fn+Shift+=
     *                        lands here too, same as Fn+=)
     */
    if (y == 2 && x == 11) { return BRUCE_INPUT_CODE_UP; }
    if (y == 3 && x == 11) { return BRUCE_INPUT_CODE_DOWN; }
    if (y == 3 && x == 10) { return BRUCE_INPUT_CODE_LEFT; }
    if (y == 3 && x == 12) { return BRUCE_INPUT_CODE_RIGHT; }
    if (y == 0 && x == 1) { return BRUCE_INPUT_CODE_BACK; }
    if (y == 0 && x == 13) { return BRUCE_INPUT_CODE_DELETE; }
    if (y == 0 && x == 11) { return BRUCE_INPUT_CODE_ZOOM_OUT; }
    if (y == 0 && x == 12) { return BRUCE_INPUT_CODE_ZOOM_IN; }
    return 0;
}

static bool input__kb_match_hotkey(
    const char *key, uint32_t *out_hold_ms, char *out_action, size_t action_size, size_t *out_hotkey_index
) {
    char chord[BRUCE_CONFIG_HOTKEY_MAX_LEN + 1] = {0};
    size_t used = 0;
#define INPUT__APPEND_CHORD_PART(part)                                                                       \
    do {                                                                                                     \
        int written = snprintf(chord + used, sizeof(chord) - used, "%s%s", used == 0 ? "" : " + ", part);    \
        if (written < 0 || (size_t)written >= sizeof(chord) - used) return false;                            \
        used += (size_t)written;                                                                             \
    } while (0)
    if (s_kb_fn_held) INPUT__APPEND_CHORD_PART("fn");
    if (s_kb_ctrl_held) INPUT__APPEND_CHORD_PART("ctrl");
    if (s_kb_alt_held) INPUT__APPEND_CHORD_PART("alt");
    if (s_kb_shift_held) INPUT__APPEND_CHORD_PART("shift");
    INPUT__APPEND_CHORD_PART(key);
#undef INPUT__APPEND_CHORD_PART

    return input_hotkey__find(chord, out_hold_ms, out_action, action_size, out_hotkey_index);
}

void input_keyboard__init(void) {
    if (hal_device_first(HAL_CLASS_KEYPAD) == NULL) {
        ESP_LOGE(TAG, "no keyboard");
        return;
    }
    s_kb_initialized = true;
    memset(s_kb_hold_hotkey, INPUT__KB_HOTKEY_NONE, sizeof(s_kb_hold_hotkey));
}

void input_keyboard__poll(void) {
    if (!s_kb_initialized) { return; }

    input__kb_scan();

    /* First pass: update modifier state. */
    input__kb_update_modifiers(s_kb_held);

    uint64_t now = input__now_ms();
    char hotkey_action[BRUCE_CONFIG_HOTKEY_ACTION_MAX_LEN + 1] = {0};
    for (int y = 0; y < INPUT__KB_ROWS; ++y) {
        for (int x = 0; x < INPUT__KB_COLS; ++x) {
            bool is_pressed = s_kb_held[y][x];
            bool was_pressed = s_kb_prev_pressed[y][x];

            if (is_pressed && !was_pressed) {
                if (now - s_kb_last_event_ms[y][x] >= INPUT__DEBOUNCE_MS) {
                    s_kb_last_event_ms[y][x] = now;
                    bool is_modifier = input__kb_is_modifier(x, y);
                    char matched_action[BRUCE_CONFIG_HOTKEY_ACTION_MAX_LEN + 1] = {0};
                    uint32_t hold_ms = 0;
                    size_t hotkey_index = INPUT__KB_HOTKEY_NONE;
                    bool matched_hotkey =
                        !is_modifier &&
                        input__kb_match_hotkey(
                            s_kb_normal[y][x], &hold_ms, matched_action, sizeof(matched_action), &hotkey_index
                        );

                    if (is_modifier) {
                        /* Modifier state is folded into normalized key events. */
                    } else if (matched_hotkey) {
                        if (hold_ms > 0) {
                            /* Defer normal input so a short press remains a normal key. */
                            s_kb_hold_pending[y][x] = true;
                            s_kb_hold_fired[y][x] = false;
                            s_kb_press_start_ms[y][x] = now;
                            s_kb_hold_ms[y][x] = hold_ms;
                            s_kb_hold_hotkey[y][x] = (uint8_t)hotkey_index;
                            memcpy(s_kb_hotkey_actions[hotkey_index], matched_action, sizeof(matched_action));
                        } else {
                            memcpy(hotkey_action, matched_action, sizeof(hotkey_action));
                            s_kb_hotkey_consumed[y][x] = true;
                        }
                    } else if (s_kb_fn_held) {
                        if (INPUT__KB_IS_ESC(x, y)) {
                            input__kb_emit(BRUCE_INPUT_PRESS, '`', '`');
                        } else {
                            int32_t nav = input__kb_decode_fn_nav(x, y);
                            if (nav != 0) {
                                /* Keep Fn navigation distinguishable from punctuation
                                 * keys that share these legacy input codes. */
                                input__kb_emit(BRUCE_INPUT_PRESS, nav, -1);
                            }
                        }
                    } else {
                        int32_t code = input__kb_char_code(input__kb_label(x, y));
                        if (INPUT__KB_IS_ESC(x, y) && code == '`') {
                            input__kb_emit(BRUCE_INPUT_PRESS, BRUCE_INPUT_CODE_BACK, -1);
                        } else if (s_kb_ctrl_held && code == ';') {
                            /* ';'/'.' already double as the UP/DOWN nav
                             * codes elsewhere (BRUCE_INPUT_CODE_UP/DOWN are
                             * literally their ASCII values -- see input.h),
                             * so Ctrl+;/Ctrl+. reads as "Ctrl+Up"/"Ctrl+Down"
                             * on this layout; terminal_app.c binds them to
                             * scrollback page up/down. Emitted with
                             * value=-1 (not code) so semantic_key checks
                             * downstream treat this as the semantic/action
                             * key it is, the same way Fn-nav codes are
                             * distinguished from a literal typed character
                             * above despite sharing a numeric value. */
                            input__kb_emit(BRUCE_INPUT_PRESS, BRUCE_INPUT_CODE_PAGE_UP, -1);
                        } else if (s_kb_ctrl_held && code == '.') {
                            input__kb_emit(BRUCE_INPUT_PRESS, BRUCE_INPUT_CODE_PAGE_DOWN, -1);
                        } else {
                            if (s_kb_ctrl_held && code >= 'a' && code <= 'z') code &= 0x1f;
                            if (s_kb_ctrl_held && code >= 'A' && code <= 'Z') code &= 0x1f;
                            if (code != 0) { input__kb_emit(BRUCE_INPUT_PRESS, code, code); }
                        }
                    }
                }
            }

            if (!is_pressed && was_pressed) {
                s_kb_last_event_ms[y][x] = now;
                /* Emit release events only for character keys (not for
                 * modifiers or Fn chords). */
                if (!input__kb_is_modifier(x, y)) {
                    if (s_kb_hold_pending[y][x]) {
                        if (!s_kb_hold_fired[y][x]) {
                            int32_t code = input__kb_char_code(s_kb_normal[y][x]);
                            if (code != 0) {
                                /* A tapped Esc replays as the semantic Back key, same as an unbound press. */
                                bool esc = INPUT__KB_IS_ESC(x, y);
                                input__kb_emit(BRUCE_INPUT_PRESS, esc ? BRUCE_INPUT_CODE_BACK : code,
                                            esc ? -1 : code);
                                input__kb_emit(BRUCE_INPUT_RELEASE, code, code);
                            }
                        }
                        s_kb_hold_pending[y][x] = false;
                        s_kb_hold_hotkey[y][x] = INPUT__KB_HOTKEY_NONE;
                    } else if (s_kb_hotkey_consumed[y][x]) {
                        s_kb_hotkey_consumed[y][x] = false;
                    } else {
                        int32_t code = input__kb_char_code(input__kb_label(x, y));
                        if (code != 0) { input__kb_emit(BRUCE_INPUT_RELEASE, code, code); }
                    }
                }
            }

            if (is_pressed && s_kb_hold_pending[y][x] && !s_kb_hold_fired[y][x] &&
                now - s_kb_press_start_ms[y][x] >= s_kb_hold_ms[y][x]) {
                s_kb_hold_fired[y][x] = true;
                input_hotkey__run_action(s_kb_hotkey_actions[s_kb_hold_hotkey[y][x]]);
            }

            s_kb_prev_pressed[y][x] = is_pressed;
        }
    }

    if (hotkey_action[0] != '\0') input_hotkey__run_action(hotkey_action);
}

bool input_keyboard__busy(void) {
    for (int y = 0; y < INPUT__KB_ROWS; ++y) {
        for (int x = 0; x < INPUT__KB_COLS; ++x) {
            if (s_kb_prev_pressed[y][x]) return true;
        }
    }
    return false;
}

#else

void input_keyboard__init(void) {}
void input_keyboard__poll(void) {}
bool input_keyboard__busy(void) { return false; }

#endif
