#include "hid_keyboard.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/input.h"

static bruce_result_t hid_keyboard__inject(bruce_input_action_t action, int32_t code, int32_t value, uint8_t modifiers) {
    bruce_input_event_t event = {
        .type = BRUCE_INPUT_KEY, .action = action, .code = code, .value = value, .x = modifiers,
    };
    return input__inject(&event);
}

/* Boot report modifier bits, left and right. */
#define HID_KEYBOARD__CTRL 0x11
#define HID_KEYBOARD__SHIFT 0x22
#define HID_KEYBOARD__ALT 0x44

static hid_keyboard__chord_handler_t s_chord_handler;

void hid_keyboard__set_chord_handler(hid_keyboard__chord_handler_t handler) { s_chord_handler = handler; }

static int32_t hid_keyboard__code(uint8_t usage, bool shift) {
    if (usage >= 0x04 && usage <= 0x1d) { return (shift ? 'A' : 'a') + usage - 0x04; }
    static const char digits[] = "1234567890";
    static const char shifted_digits[] = "!@#$%^&*()";
    if (usage >= 0x1e && usage <= 0x27) {
        return shift ? shifted_digits[usage - 0x1e] : digits[usage - 0x1e];
    }
    switch (usage) {
        case 0x28: return BRUCE_INPUT_CODE_SELECT;
        case 0x29: return BRUCE_INPUT_CODE_BACK;
        case 0x2a: return '\b';
        case 0x2b: return '\t';
        case 0x2c: return ' ';
        case 0x2d: return shift ? '_' : '-';
        case 0x2e: return shift ? '+' : '=';
        case 0x2f: return shift ? '{' : '[';
        case 0x30: return shift ? '}' : ']';
        case 0x31: /* The \| key: many keyboards send one of the non-US codes for it. */
        case 0x32:
        case 0x64: return shift ? '|' : '\\';
        case 0x33: return shift ? ':' : ';';
        case 0x34: return shift ? '"' : '\'';
        case 0x35: return shift ? '~' : '`';
        case 0x36: return shift ? '<' : ',';
        case 0x37: return shift ? '>' : '.';
        case 0x38: return shift ? '?' : '/';
        case 0x4b: return BRUCE_INPUT_CODE_PAGE_UP;
        case 0x4c: return BRUCE_INPUT_CODE_DELETE;
        case 0x4e: return BRUCE_INPUT_CODE_PAGE_DOWN;
        case 0x4f: return BRUCE_INPUT_CODE_RIGHT;
        case 0x50: return BRUCE_INPUT_CODE_LEFT;
        case 0x51: return BRUCE_INPUT_CODE_DOWN;
        case 0x52: return BRUCE_INPUT_CODE_UP;
        default: return 0;
    }
}

/* Navigation and action keys whose codes are also printable characters
 * (BRUCE_INPUT_CODE_UP is ';', BACK is '`'): value -1 tells them apart from
 * typing, as the built-in keyboard does. */
static bool hid_keyboard__is_action(uint8_t usage) {
    return usage == 0x29 || usage == 0x4b || usage == 0x4c || (usage >= 0x4e && usage <= 0x52);
}

/* The key's name in a hotkey chord, as the built-in keyboard labels it:
 * the unshifted character, or a word. NULL for keys chords don't use. */
static bool hid_keyboard__key_name(uint8_t usage, char *out, size_t size) {
    const char *word = NULL;
    switch (usage) {
        case 0x28: word = "enter"; break;
        case 0x29: word = "esc"; break;
        case 0x2a: word = "backspace"; break;
        case 0x2b: word = "tab"; break;
        case 0x2c: word = "space"; break;
        default: break;
    }
    if (word != NULL) return snprintf(out, size, "%s", word) < (int)size;
    if (hid_keyboard__is_action(usage)) return false;
    int32_t code = hid_keyboard__code(usage, false);
    if (code <= ' ' || code > '~') return false;
    return snprintf(out, size, "%c", (char)code) < (int)size;
}

/* Offers a press to the chord handler: "ctrl + alt + shift + key". */
static bool hid_keyboard__chord(uint8_t usage, uint8_t modifiers) {
    if (s_chord_handler == NULL) return false;
    char key[12];
    if (!hid_keyboard__key_name(usage, key, sizeof(key))) return false;
    char chord[48];
    snprintf(chord, sizeof(chord), "%s%s%s%s", (modifiers & HID_KEYBOARD__CTRL) ? "ctrl + " : "",
             (modifiers & HID_KEYBOARD__ALT) ? "alt + " : "", (modifiers & HID_KEYBOARD__SHIFT) ? "shift + " : "", key);
    return s_chord_handler(chord);
}

bruce_result_t hid_keyboard__report(hid_keyboard_t *keyboard, const uint8_t *data, size_t length) {
    if (data == NULL || length < 8) return BRUCE_ERR_INVALID_ARGUMENT;
    for (size_t i = 2; i < 8; ++i) {
        if (data[i] == 1) return BRUCE_OK;
    }
    bool shift = (data[0] & HID_KEYBOARD__SHIFT) != 0;
    bool ctrl = (data[0] & HID_KEYBOARD__CTRL) != 0;
    bruce_result_t result = BRUCE_OK;

    for (size_t old = 0; old < 6; ++old) {
        if (keyboard->usages[old] == 0) continue;
        bool retained = false;
        for (size_t current = 0; current < 6; ++current) {
            if (data[current + 2] == keyboard->usages[old]) retained = true;
        }
        if (!retained && keyboard->codes[old] != 0) {
            bruce_result_t injected =
                hid_keyboard__inject(BRUCE_INPUT_RELEASE, keyboard->codes[old], 0, data[0]);
            if (result == BRUCE_OK && injected != BRUCE_OK) result = injected;
        }
    }

    uint8_t next_usages[6] = {0};
    int32_t next_codes[6] = {0};
    for (size_t current = 0; current < 6; ++current) {
        uint8_t usage = data[current + 2];
        next_usages[current] = usage;
        if (usage == 0 || usage == 1) continue;
        bool retained = false;
        for (size_t old = 0; old < 6; ++old) {
            if (keyboard->usages[old] == usage) {
                retained = true;
                next_codes[current] = keyboard->codes[old];
                break;
            }
        }
        if (!retained) {
            /* A chord the handler takes is neither pressed nor released. */
            if (hid_keyboard__chord(usage, data[0])) continue;
            int32_t code = hid_keyboard__code(usage, shift);
            int32_t value = hid_keyboard__is_action(usage) ? -1 : code;
            if (ctrl && ((code >= 'a' && code <= 'z') || (code >= 'A' && code <= 'Z'))) value = code = code & 0x1f;
            next_codes[current] = code;
            if (code != 0) {
                bruce_result_t injected = hid_keyboard__inject(BRUCE_INPUT_PRESS, code, value, data[0]);
                if (result == BRUCE_OK && injected != BRUCE_OK) result = injected;
            }
        }
    }
    memcpy(keyboard->usages, next_usages, sizeof(keyboard->usages));
    memcpy(keyboard->codes, next_codes, sizeof(keyboard->codes));
    return result;
}

void hid_keyboard__release_all(hid_keyboard_t *keyboard) {
    static const uint8_t none[8] = {0};
    (void)hid_keyboard__report(keyboard, none, sizeof(none));
    memset(keyboard, 0, sizeof(*keyboard));
}
