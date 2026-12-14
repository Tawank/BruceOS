#include "usb_keyboard_app.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/config.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/input.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/usb.h"

#define USB_KEYBOARD__TITLE "USB Keyboard"
#define USB_KEYBOARD__SHIFT (BRUCE_USB_HID_MOD_LSHIFT | BRUCE_USB_HID_MOD_RSHIFT)
#define USB_KEYBOARD__CTRL (BRUCE_USB_HID_MOD_LCTRL | BRUCE_USB_HID_MOD_RCTRL)
#define USB_KEYBOARD__FIRST_MODIFIER 0xe0 /* HID usages 0xe0..0xe7 are the modifier keys. */
#define USB_KEYBOARD__MAX_KEYS 24

typedef struct {
    const char *label;
    uint8_t key; /* HID usage. */
} usb_keyboard__key_t;

typedef struct {
    const char *label;
    const usb_keyboard__key_t *keys;
    size_t count;
} usb_keyboard__section_t;

static const usb_keyboard__key_t s_special[] = {
    {"Enter", 0x28},       {"Tab", 0x2b},       {"Escape", 0x29},      {"Backspace", 0x2a},
    {"Space", 0x2c},       {"Win / Cmd", 0xe3}, {"Menu", 0x65},        {"Print Screen", 0x46},
    {"Caps Lock", 0x39},   {"Num Lock", 0x53},  {"Scroll Lock", 0x47}, {"Pause", 0x48},
};
static const usb_keyboard__key_t s_navigation[] = {
    {"Up", 0x52},   {"Down", 0x51}, {"Left", 0x50},    {"Right", 0x4f},     {"Delete", 0x4c},
    {"Home", 0x4a}, {"End", 0x4d},  {"Page Up", 0x4b}, {"Page Down", 0x4e}, {"Insert", 0x49},
};
static const usb_keyboard__key_t s_function[USB_KEYBOARD__MAX_KEYS] = {
    {"F1", 0x3a},  {"F2", 0x3b},  {"F3", 0x3c},  {"F4", 0x3d},  {"F5", 0x3e},  {"F6", 0x3f},
    {"F7", 0x40},  {"F8", 0x41},  {"F9", 0x42},  {"F10", 0x43}, {"F11", 0x44}, {"F12", 0x45},
    {"F13", 0x68}, {"F14", 0x69}, {"F15", 0x6a}, {"F16", 0x6b}, {"F17", 0x6c}, {"F18", 0x6d},
    {"F19", 0x6e}, {"F20", 0x6f}, {"F21", 0x70}, {"F22", 0x71}, {"F23", 0x72}, {"F24", 0x73},
};
static const usb_keyboard__key_t s_numpad[] = {
    {"0", 0x62}, {"1", 0x59}, {"2", 0x5a}, {"3", 0x5b}, {"4", 0x5c}, {"5", 0x5d}, {"6", 0x5e},     {"7", 0x5f},
    {"8", 0x60}, {"9", 0x61}, {".", 0x63}, {"/", 0x54}, {"*", 0x55}, {"-", 0x56}, {"+", 0x57}, {"Enter", 0x58},
};
#define USB_KEYBOARD__SECTION(label, keys) {label, keys, sizeof(keys) / sizeof((keys)[0])}
static const usb_keyboard__section_t s_sections[] = {
    USB_KEYBOARD__SECTION("Special keys", s_special),
    USB_KEYBOARD__SECTION("Navigation keys", s_navigation),
    USB_KEYBOARD__SECTION("Function keys", s_function),
    USB_KEYBOARD__SECTION("Numpad keys", s_numpad),
};
#define USB_KEYBOARD__SECTIONS (sizeof(s_sections) / sizeof(s_sections[0]))

/* In the order of their HID bits. */
static const char *const s_modifiers[] = {"Ctrl", "Shift", "Alt", "Win / Cmd"};
#define USB_KEYBOARD__MODIFIERS (sizeof(s_modifiers) / sizeof(s_modifiers[0]))

/* "Ctrl + Alt + ", or nothing. */
static void usb_keyboard__modifier_names(uint8_t modifiers, char *out, size_t size) {
    size_t used = 0;
    out[0] = '\0';
    for (size_t i = 0; i < USB_KEYBOARD__MODIFIERS && used < size; ++i) {
        if (modifiers & (1u << i)) used += (size_t)snprintf(out + used, size - used, "%s + ", s_modifiers[i]);
    }
}

/* Presses and releases a key. Says why when it didn't reach the computer. */
static bool usb_keyboard__tap(uint8_t modifiers, uint8_t key) {
    if (key >= USB_KEYBOARD__FIRST_MODIFIER) {
        modifiers |= (uint8_t)(1u << (key - USB_KEYBOARD__FIRST_MODIFIER));
        key = 0;
    }
    bruce_result_t result = usb__hid_key_tap(modifiers, key);
    if (result == BRUCE_OK) return true;
    const char *reason = result == BRUCE_ERR_NOT_FOUND ? "No computer is connected" : result__to_string(result);
    (void)dialog__message(BRUCE_DIALOG_ERROR, USB_KEYBOARD__TITLE, reason);
    return false;
}

static void usb_keyboard__type_text(uint8_t modifiers) {
    char text[128] = "", names[40], prompt[64];
    usb_keyboard__modifier_names(modifiers, names, sizeof(names));
    snprintf(prompt, sizeof(prompt), "%s%s", names, names[0] != '\0' ? "key:" : "Text to type:");
    if (dialog__text_input(USB_KEYBOARD__TITLE, prompt, NULL, false, text, sizeof(text)) != BRUCE_OK) return;
    for (const char *c = text; *c != '\0'; ++c) {
        uint8_t shift = 0, key = 0;
        if (usb__hid_text_key(*c, &shift, &key) && !usb_keyboard__tap(modifiers | shift, key)) return;
    }
}

/* Each key picked is sent at once, with the modifiers, until Back. */
static void usb_keyboard__section(const usb_keyboard__section_t *section, uint8_t modifiers) {
    char names[40], title[64];
    usb_keyboard__modifier_names(modifiers, names, sizeof(names));
    snprintf(title, sizeof(title), "%s%s", names, section->label);
    bruce_dialog_choice_t choices[USB_KEYBOARD__MAX_KEYS + 1] = {0};
    for (size_t i = 0; i < section->count; ++i) choices[i].label = section->keys[i].label;
    choices[section->count].label = "Back";
    size_t selected = 0;
    while (dialog__choice_ex(title, NULL, choices, section->count + 1, &selected, BRUCE_DIALOG_WINDOW) == BRUCE_OK &&
           selected < section->count) {
        (void)usb_keyboard__tap(modifiers, section->keys[selected].key);
    }
}

static bruce_result_t usb_keyboard__poll(void *context, bool *out_complete) {
    *out_complete = usb__connected() != *(const bool *)context;
    return BRUCE_OK;
}

/* Modifiers ticked here go with the next text or keys picked. With a built-in
 * keyboard they go with the next key typed, and Back returns to typing.
 * Returns false to leave the app. */
static bool usb_keyboard__menu(uint8_t *modifiers, bool typing) {
    enum { FIRST, MODIFIERS, SECTIONS = MODIFIERS + USB_KEYBOARD__MODIFIERS, EXIT = SECTIONS + USB_KEYBOARD__SECTIONS, COUNT };
    size_t selected = 0;
    for (;;) {
        bruce_dialog_choice_t choices[COUNT] = {0};
        choices[FIRST].label = typing ? "Escape" : "Type text";
        for (size_t i = 0; i < USB_KEYBOARD__MODIFIERS; ++i) {
            choices[MODIFIERS + i].label = s_modifiers[i];
            choices[MODIFIERS + i].right_text = (*modifiers & (1u << i)) ? "ON" : "OFF";
        }
        for (size_t i = 0; i < USB_KEYBOARD__SECTIONS; ++i) choices[SECTIONS + i].label = s_sections[i].label;
        choices[EXIT].label = "Exit";

        bool connected = usb__connected(), changed = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = usb_keyboard__poll,
            .poll_context = &connected,
            .poll_interval_ms = 250,
            .out_poll_complete = &changed,
        };
        const char *title = connected ? USB_KEYBOARD__TITLE : USB_KEYBOARD__TITLE ": waiting for a computer";
        bruce_result_t result = dialog__choice_ex(title, NULL, choices, COUNT, &selected, &options);
        if (result == BRUCE_ERR_CANCELLED) return typing;
        if (result != BRUCE_OK || (!changed && selected == EXIT)) return false;
        if (changed) continue;
        if (selected >= MODIFIERS && selected < SECTIONS) {
            *modifiers ^= (uint8_t)(1u << (selected - MODIFIERS));
            continue;
        }
        uint8_t held = *modifiers;
        *modifiers = 0;
        if (selected >= SECTIONS) {
            usb_keyboard__section(&s_sections[selected - SECTIONS], held);
        } else if (typing) {
            (void)usb_keyboard__tap(held, 0x29);
            return true;
        } else {
            usb_keyboard__type_text(held);
        }
    }
}

/* The key that was pressed on the built-in keyboard, undoing what the input
 * driver folded into the character. */
static bool usb_keyboard__key(const bruce_input_event_t *event, uint8_t *out_modifiers, uint8_t *out_key) {
    uint8_t modifiers = (uint8_t)event->x, shift = 0;
    if (event->value == -1) {
        /* A navigation key: its code may also be a character's. */
        switch (event->code) {
            case BRUCE_INPUT_CODE_UP: *out_key = 0x52; break;
            case BRUCE_INPUT_CODE_DOWN: *out_key = 0x51; break;
            case BRUCE_INPUT_CODE_LEFT: *out_key = 0x50; break;
            case BRUCE_INPUT_CODE_RIGHT: *out_key = 0x4f; break;
            case BRUCE_INPUT_CODE_DELETE: *out_key = 0x4c; break;
            /* On the built-in keyboard these are Ctrl chords. */
            case BRUCE_INPUT_CODE_PAGE_UP: *out_key = 0x4b; modifiers &= ~USB_KEYBOARD__CTRL; break;
            case BRUCE_INPUT_CODE_PAGE_DOWN: *out_key = 0x4e; modifiers &= ~USB_KEYBOARD__CTRL; break;
            default: return false;
        }
    } else if (event->code >= 0x01 && event->code <= 0x1a && event->code != '\b' && event->code != '\t' &&
               event->code != '\n') {
        *out_key = (uint8_t)(0x04 + event->code - 1); /* Ctrl+A..Z */
        modifiers |= BRUCE_USB_HID_MOD_LCTRL;
    } else {
        if (event->code <= 0 || event->code > '~' || !usb__hid_text_key((char)event->code, &shift, out_key)) return false;
        /* The character says whether the computer needs Shift; the T-Deck's '1' doesn't. */
        if (event->code > ' ') modifiers &= ~USB_KEYBOARD__SHIFT;
    }
    *out_modifiers = modifiers | shift;
    return true;
}

static uint32_t usb_keyboard__draw(bool connected, uint8_t modifiers) {
    if (display__begin_frame() != BRUCE_OK) return 0;
    bruce_dialog_window_area_t area = {0};
    (void)dialog__draw_window(&area);
    int scale = display__ui_scale();
    int16_t char_width = 6, char_height = 8;
    (void)display__get_font_metrics(&char_width, &char_height);
    int row = char_height * scale * 2, centre = area.x + area.width / 2, y = area.y + (area.height - row * 3) / 2;
    char next[48];
    usb_keyboard__modifier_names(modifiers, next, sizeof(next) - 8);
    if (next[0] != '\0') strcat(next, "key");
    (void)display__set_text_size((float)scale);
    (void)display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
    (void)display__set_text_color(config__get_color_primary());
    (void)display__draw_centre_string(connected ? "Typing on the computer" : "Waiting for a computer", (int16_t)centre,
                                      (int16_t)y);
    (void)display__set_text_color(config__get_color_text());
    (void)display__draw_centre_string(next, (int16_t)centre, (int16_t)(y + row));
    (void)display__set_text_color(config__get_color_text_muted());
    (void)display__draw_centre_string("Esc: more keys, exit", (int16_t)centre, (int16_t)(y + row * 2));
    (void)display__present();
    return display__is_epaper() ? 0 : area.refresh_interval_ms;
}

/* Passes the built-in keyboard on to the computer. */
static int usb_keyboard__type(void) {
    uint8_t ticked = 0;
    bool redraw = true, drawn_connected = false;
    uint64_t drawn_at = 0;
    uint32_t refresh_ms = 0;
    bruce_input_touch_t touch = {0};
    (void)input__flush();
    while (usb__mode() == BRUCE_USB_MODE_HID) {
        bool connected = usb__connected();
        uint64_t now = runtime__now();
        if (display__viewport_changed() || connected != drawn_connected) redraw = true;
        if (redraw || (refresh_ms > 0 && now - drawn_at >= refresh_ms)) {
            refresh_ms = usb_keyboard__draw(connected, ticked);
            drawn_at = now;
            drawn_connected = connected;
            redraw = false;
        }

        bruce_input_event_t event;
        bruce_result_t result = input__read(&event, 100);
        if (result == BRUCE_ERR_TIMEOUT) continue;
        if (result == BRUCE_ERR_NOT_FOREGROUND) {
            (void)usb__hid_keyboard(0, NULL); /* The release goes to another app. */
            redraw = true;
            if (runtime__delay(50) != BRUCE_OK) return BRUCE_ERR_CANCELLED;
            continue;
        }
        if (result != BRUCE_OK) return result;

        uint8_t modifiers, key;
        bool pressed = event.action == BRUCE_INPUT_PRESS;
        bool menu = event.type == BRUCE_INPUT_TOUCH
                        ? input__touch_gesture(&touch, &event) == BRUCE_INPUT_GESTURE_TAP
                        : pressed && event.code == BRUCE_INPUT_CODE_BACK &&
                              (event.type == BRUCE_INPUT_BUTTON || event.value == -1);
        if (menu) {
            (void)usb__hid_keyboard(0, NULL);
            if (!usb_keyboard__menu(&ticked, true)) return BRUCE_OK;
            (void)input__flush();
            redraw = true;
        } else if (event.type == BRUCE_INPUT_KEY && event.action == BRUCE_INPUT_RELEASE) {
            (void)usb__hid_keyboard(0, NULL);
        } else if (event.type == BRUCE_INPUT_KEY && pressed && usb_keyboard__key(&event, &modifiers, &key)) {
            /* Held until it is released, so the computer repeats it. */
            (void)usb__hid_keyboard(modifiers | ticked, (const uint8_t[6]){key});
            if (ticked != 0) redraw = true;
            ticked = 0;
        }
    }
    return BRUCE_OK;
}

int usb_keyboard_app_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    if (!usb__mode_supported(BRUCE_USB_MODE_HID)) {
        (void)dialog__message(BRUCE_DIALOG_ERROR, USB_KEYBOARD__TITLE, "This device can't be a USB keyboard");
        return BRUCE_ERR_UNSUPPORTED;
    }
    bruce_usb_mode_t before = usb__mode();
    bruce_result_t result = before == BRUCE_USB_MODE_HID ? BRUCE_OK : usb__set_mode(BRUCE_USB_MODE_HID);
    if (result != BRUCE_OK) {
        (void)dialog__message(BRUCE_DIALOG_ERROR, USB_KEYBOARD__TITLE, result__to_string(result));
        return result;
    }
    if (input__has_keyboard()) {
        result = usb_keyboard__type();
    } else {
        uint8_t ticked = 0;
        (void)usb_keyboard__menu(&ticked, false);
    }
    (void)usb__hid_keyboard(0, NULL);
    if (before != BRUCE_USB_MODE_HID && usb__mode() == BRUCE_USB_MODE_HID) (void)usb__set_mode(before);
    return result;
}
