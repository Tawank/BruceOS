#include "input_bridge_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/app_runner.h"
#include "core_sdk/bluetooth_hid_device.h"
#include "core_sdk/config.h"
#include "core_sdk/device.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/input.h"
#include "core_sdk/process.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/usb.h"

#define INPUT_BRIDGE__TITLE "Input Bridge"
#define INPUT_BRIDGE__SHIFT (BRUCE_HID_MOD_LSHIFT | BRUCE_HID_MOD_RSHIFT)
#define INPUT_BRIDGE__CTRL (BRUCE_HID_MOD_LCTRL | BRUCE_HID_MOD_RCTRL)
#define INPUT_BRIDGE__ENTER 0x28  /* HID usage. */
#define INPUT_BRIDGE__ESCAPE 0x29 /* HID usage. */
#define INPUT_BRIDGE__AC_BACK 0x0224 /* Consumer page navigation. */
#define INPUT_BRIDGE__FIRST_MODIFIER 0xe0 /* HID usages 0xe0..0xe7 are the modifier keys. */
#define INPUT_BRIDGE__MAX_KEYS 26

/* The screen as a touchpad. */
#define INPUT_BRIDGE__LEFT 0x01 /* Mouse buttons. */
#define INPUT_BRIDGE__RIGHT 0x02
#define INPUT_BRIDGE__STILL_PX 6       /* Per UI scale: a finger that moved less is a tap. */
#define INPUT_BRIDGE__SCROLL_PX 12     /* Per UI scale: a wheel step. */
#define INPUT_BRIDGE__HOLD_MS 500u     /* A longer tap is a right click. */
#define INPUT_BRIDGE__SETUP_MS 5000u /* A device just connected may take this long to accept the rest. */
#define INPUT_BRIDGE__TAP_DRAG_MS 300u /* A finger back this soon after a tap drags. */

#define INPUT_BRIDGE__MEDIA 0x8000u /* The key is a Consumer page usage... */
#define INPUT_BRIDGE__HOLD 0x4000u  /* ...held this long, else tapped. */
#define INPUT_BRIDGE__MEDIA_HOLD_MS 1000u
#define INPUT_BRIDGE__USAGE 0x03ffu

typedef struct {
    const char *label;
    uint16_t key; /* HID usage, Keyboard page unless INPUT_BRIDGE__MEDIA. */
} input_bridge__key_t;

typedef struct {
    const char *id; /* For "--keys". */
    const char *label;
    const input_bridge__key_t *keys;
    size_t count;
} input_bridge__section_t;

static const input_bridge__key_t s_letters[] = {
    {"a", 0x04}, {"b", 0x05}, {"c", 0x06}, {"d", 0x07}, {"e", 0x08}, {"f", 0x09}, {"g", 0x0a}, {"h", 0x0b}, {"i", 0x0c},
    {"j", 0x0d}, {"k", 0x0e}, {"l", 0x0f}, {"m", 0x10}, {"n", 0x11}, {"o", 0x12}, {"p", 0x13}, {"q", 0x14}, {"r", 0x15},
    {"s", 0x16}, {"t", 0x17}, {"u", 0x18}, {"v", 0x19}, {"w", 0x1a}, {"x", 0x1b}, {"y", 0x1c}, {"z", 0x1d},
};
static const input_bridge__key_t s_symbols[] = {
    {"1", 0x1e}, {"2", 0x1f}, {"3", 0x20}, {"4", 0x21}, {"5", 0x22}, {"6", 0x23}, {"7", 0x24},
    {"8", 0x25}, {"9", 0x26}, {"0", 0x27}, {"-", 0x2d}, {"=", 0x2e}, {"[", 0x2f}, {"]", 0x30},
    {"\\", 0x31}, {";", 0x33}, {"'", 0x34}, {"`", 0x35}, {",", 0x36}, {".", 0x37}, {"/", 0x38},
};
static const input_bridge__key_t s_special[] = {
    {"Enter", 0x28},       {"Tab", 0x2b},       {"Escape", INPUT_BRIDGE__ESCAPE},      {"Backspace", 0x2a},
    {"Space", 0x2c},       {"Win / Cmd", 0xe3}, {"Menu", 0x65},        {"Print Screen", 0x46},
    {"Caps Lock", 0x39},   {"Num Lock", 0x53},  {"Scroll Lock", 0x47}, {"Pause", 0x48},
};
static const input_bridge__key_t s_navigation[] = {
    {"Up", 0x52},   {"Down", 0x51}, {"Left", 0x50},    {"Right", 0x4f},     {"Delete", 0x4c},
    {"Home", 0x4a}, {"End", 0x4d},  {"Page Up", 0x4b}, {"Page Down", 0x4e}, {"Insert", 0x49},
};
static const input_bridge__key_t s_function[] = {
    {"F1", 0x3a},  {"F2", 0x3b},  {"F3", 0x3c},  {"F4", 0x3d},  {"F5", 0x3e},  {"F6", 0x3f},
    {"F7", 0x40},  {"F8", 0x41},  {"F9", 0x42},  {"F10", 0x43}, {"F11", 0x44}, {"F12", 0x45},
    {"F13", 0x68}, {"F14", 0x69}, {"F15", 0x6a}, {"F16", 0x6b}, {"F17", 0x6c}, {"F18", 0x6d},
    {"F19", 0x6e}, {"F20", 0x6f}, {"F21", 0x70}, {"F22", 0x71}, {"F23", 0x72}, {"F24", 0x73},
};
static const input_bridge__key_t s_numpad[] = {
    {"0", 0x62}, {"1", 0x59}, {"2", 0x5a}, {"3", 0x5b}, {"4", 0x5c}, {"5", 0x5d}, {"6", 0x5e},     {"7", 0x5f},
    {"8", 0x60}, {"9", 0x61}, {".", 0x63}, {"/", 0x54}, {"*", 0x55}, {"-", 0x56}, {"+", 0x57}, {"Enter", 0x58},
};
/* As legacy Bruce's Media Commands: Android takes them all. */
static const input_bridge__key_t s_media[] = {
    {"Screenshot", 0x46}, /* Print Screen. */
    {"Play / Pause", INPUT_BRIDGE__MEDIA | 0xcd},
    {"Stop", INPUT_BRIDGE__MEDIA | 0xb7},
    {"Next track", INPUT_BRIDGE__MEDIA | 0xb5},
    {"Previous track", INPUT_BRIDGE__MEDIA | 0xb6},
    {"Volume +", INPUT_BRIDGE__MEDIA | 0xe9},
    {"Volume -", INPUT_BRIDGE__MEDIA | 0xea},
    {"Hold Volume +", INPUT_BRIDGE__MEDIA | INPUT_BRIDGE__HOLD | 0xe9},
    {"Mute", INPUT_BRIDGE__MEDIA | 0xe2},
};
#define INPUT_BRIDGE__SECTION(id, label, keys) {id, label, keys, sizeof(keys) / sizeof((keys)[0])}
static const input_bridge__section_t s_sections[] = {
    INPUT_BRIDGE__SECTION("letters", "Letters", s_letters),
    INPUT_BRIDGE__SECTION("symbols", "Numbers and symbols", s_symbols),
    INPUT_BRIDGE__SECTION("special", "Special keys", s_special),
    INPUT_BRIDGE__SECTION("navigation", "Navigation keys", s_navigation),
    INPUT_BRIDGE__SECTION("function", "Function keys", s_function),
    INPUT_BRIDGE__SECTION("numpad", "Numpad keys", s_numpad),
    INPUT_BRIDGE__SECTION("media", "Media keys", s_media),
};
#define INPUT_BRIDGE__SECTIONS (sizeof(s_sections) / sizeof(s_sections[0]))

/* In the order of their HID bits. */
static const char *const s_modifiers[] = {"Ctrl", "Shift", "Alt", "Win / Cmd"};
#define INPUT_BRIDGE__MODIFIERS (sizeof(s_modifiers) / sizeof(s_modifiers[0]))

/* Over Bluetooth, else USB. Changes only when a later start asks for the other. */
static bool s_bluetooth;
/* The connected device didn't take the last mouse or gamepad report. */
static bool s_mouse_refused, s_gamepad_refused;
/* "--keys": the one section shown, instead of the menu. */
static const input_bridge__section_t *s_keys;
/* The app is single-instance: a later start brings this one back and leaves
 * its arguments here. The screens unwind and the app reopens with them. */
#define INPUT_BRIDGE__ARGS 8
static char s_args[96], s_next_args[96];
static char *s_next_argv[INPUT_BRIDGE__ARGS];
static int s_next_argc;
static bool s_switch; /* The later start wants the other transport. */
/* The gamepad plugged into Bruce. */
static hid__gamepad_t s_gamepad;

/* ---- USB or Bluetooth -------------------------------------------------------- */

static bool input_bridge__connected(void) { return s_bluetooth ? bluetooth_hid_device__connected() : usb__connected(); }

/* Holds the keys down until the next report; none (NULL) releases them. */
static bruce_result_t input_bridge__report(uint8_t modifiers, const uint8_t keys[6]) {
    return s_bluetooth ? bluetooth_hid_device__keyboard(modifiers, keys) : usb__hid_keyboard(modifiers, keys);
}

static bruce_result_t input_bridge__media(uint16_t usage) {
    return s_bluetooth ? bluetooth_hid_device__consumer(usage) : usb__hid_consumer(usage);
}

static bruce_result_t input_bridge__mouse(uint8_t buttons, int dx, int dy, int wheel) {
    if (!s_bluetooth) return usb__hid_mouse(buttons, dx, dy, wheel);
    bruce_result_t result = bluetooth_hid_device__mouse(buttons, dx, dy, wheel);
    s_mouse_refused = result == BRUCE_ERR_UNSUPPORTED;
    return result;
}

static void input_bridge__send_gamepad(void) {
    s_gamepad_refused = bluetooth_hid_device__gamepad(&s_gamepad) == BRUCE_ERR_UNSUPPORTED;
}

/* Takes a gamepad's event into s_gamepad; false if it is something else's. */
static bool input_bridge__gamepad(const bruce_input_event_t *event) {
    if (!s_bluetooth || event->type != BRUCE_INPUT_BUTTON) return false;
    int32_t code = event->code;
    if (event->action == BRUCE_INPUT_CHANGE) {
        if (code >= BRUCE_INPUT_CODE_GAMEPAD_AXIS_X && code <= BRUCE_INPUT_CODE_GAMEPAD_AXIS_RY) {
            s_gamepad.axes[code - BRUCE_INPUT_CODE_GAMEPAD_AXIS_X] = (int8_t)event->value;
        } else if (code == BRUCE_INPUT_CODE_GAMEPAD_TRIGGER_L || code == BRUCE_INPUT_CODE_GAMEPAD_TRIGGER_R) {
            s_gamepad.triggers[code - BRUCE_INPUT_CODE_GAMEPAD_TRIGGER_L] = (uint8_t)event->value;
        } else {
            return false;
        }
        return true;
    }
    uint16_t button = 0;
    uint8_t direction = 0;
    switch (code) {
        case BRUCE_INPUT_CODE_UP: direction = BRUCE_HID_GAMEPAD_UP; break;
        case BRUCE_INPUT_CODE_RIGHT: direction = BRUCE_HID_GAMEPAD_RIGHT; break;
        case BRUCE_INPUT_CODE_DOWN: direction = BRUCE_HID_GAMEPAD_DOWN; break;
        case BRUCE_INPUT_CODE_LEFT: direction = BRUCE_HID_GAMEPAD_LEFT; break;
        case BRUCE_INPUT_CODE_HOME: button = BRUCE_HID_GAMEPAD_HOME; break;
        default:
            if (code < BRUCE_INPUT_CODE_BUTTON_A || code > BRUCE_INPUT_CODE_BUTTON_THUMB_R) return false;
            button = (uint16_t)(1u << (code - BRUCE_INPUT_CODE_BUTTON_A));
            break;
    }
    if (event->action == BRUCE_INPUT_PRESS) {
        s_gamepad.buttons |= button;
        s_gamepad.dpad |= direction;
    } else {
        s_gamepad.buttons &= (uint16_t)~button;
        s_gamepad.dpad &= (uint8_t)~direction;
    }
    return true;
}

static const char *input_bridge__error(bruce_result_t result) {
    if (result == BRUCE_ERR_NOT_FOUND) return "Nothing is connected";
    if (result == BRUCE_ERR_UNSUPPORTED) return "This device can't do that";
    if (s_bluetooth && (result == BRUCE_ERR_IO || result == BRUCE_ERR_NO_MEMORY)) {
        return "Bluetooth did not start. Turn Wi-Fi off and try again";
    }
    return result__to_string(result);
}

/* ---- Sending ----------------------------------------------------------------- */

/* "Ctrl + Alt + ", or nothing. */
static void input_bridge__modifier_names(uint8_t modifiers, char *out, size_t size) {
    size_t used = 0;
    out[0] = '\0';
    for (size_t i = 0; i < INPUT_BRIDGE__MODIFIERS && used < size; ++i) {
        if (modifiers & (1u << i)) used += (size_t)snprintf(out + used, size - used, "%s + ", s_modifiers[i]);
    }
}

/* Presses and releases a key. Says why when it wasn't received. */
static bool input_bridge__tap(uint8_t modifiers, uint8_t key) {
    if (key >= INPUT_BRIDGE__FIRST_MODIFIER) {
        modifiers |= (uint8_t)(1u << (key - INPUT_BRIDGE__FIRST_MODIFIER));
        key = 0;
    }
    const uint8_t keys[6] = {key};
    bruce_result_t result = input_bridge__report(modifiers, keys);
    bruce_result_t released = input_bridge__report(0, NULL);
    if (result == BRUCE_OK) result = released;
    if (result == BRUCE_OK) return true;
    (void)dialog__message(BRUCE_DIALOG_ERROR, INPUT_BRIDGE__TITLE, input_bridge__error(result));
    return false;
}

static void input_bridge__type_text(uint8_t modifiers) {
    char text[128] = "", names[40], prompt[64];
    input_bridge__modifier_names(modifiers, names, sizeof(names));
    snprintf(prompt, sizeof(prompt), "%s%s", names, names[0] != '\0' ? "key:" : "Text to type:");
    if (dialog__text_input(INPUT_BRIDGE__TITLE, prompt, NULL, false, text, sizeof(text)) != BRUCE_OK) return;
    for (const char *c = text; *c != '\0'; ++c) {
        uint8_t shift = 0, key = 0;
        if (usb__hid_text_key(*c, &shift, &key) && !input_bridge__tap(modifiers | shift, key)) return;
    }
}

/* What the screens depend on. `plugged`: a USB keyboard, mouse or gamepad may be. */
typedef struct {
    bool connected, touch, plugged;
} input_bridge__state_t;

static input_bridge__state_t input_bridge__state(void) {
    return (input_bridge__state_t){
        .connected = input_bridge__connected(),
        .touch = input__has_touch(),
        .plugged = s_bluetooth && usb__mode() == BRUCE_USB_MODE_HOST,
    };
}

/* argv[1..] as one string, to tell a start that asks for something else. */
static void input_bridge__join(int argc, char *const *argv, char *out, size_t size) {
    size_t used = 0;
    out[0] = '\0';
    for (int i = 1; i < argc && used < size; ++i) used += (size_t)snprintf(out + used, size - used, "%s ", argv[i]);
}

/* Whether a later start waits with other arguments: the screens then return. */
static bool input_bridge__restarting(void) {
    if (s_next_argc > 0) return true;
    int argc = runtime__take_launch_args(s_next_args, sizeof(s_next_args), s_next_argv, INPUT_BRIDGE__ARGS);
    if (argc <= 0) return false;
    char joined[sizeof(s_args)];
    input_bridge__join(argc, s_next_argv, joined, sizeof(joined));
    if (strcmp(joined, s_args) == 0) return false; /* The same: it just came back. */
    s_next_argc = argc;
    return true;
}

static bruce_result_t input_bridge__poll(void *context, bool *out_complete) {
    const input_bridge__state_t *shown = context, now = input_bridge__state();
    *out_complete = now.connected != shown->connected || now.touch != shown->touch ||
                    now.plugged != shown->plugged || input_bridge__restarting();
    return BRUCE_OK;
}

/* Presses a media key, holds it if it says so, and releases it. */
static void input_bridge__media_key(uint16_t key) {
    bruce_result_t result = input_bridge__media(key & INPUT_BRIDGE__USAGE);
    if (result == BRUCE_OK && (key & INPUT_BRIDGE__HOLD)) (void)runtime__delay(INPUT_BRIDGE__MEDIA_HOLD_MS);
    bruce_result_t released = input_bridge__media(0);
    if (result == BRUCE_OK) result = released;
    if (result == BRUCE_OK) return;
    /* Paired before Bruce had media keys: the device has to look again. */
    const char *why = s_bluetooth && result == BRUCE_ERR_UNSUPPORTED ? "No media keys: forget and pair again"
                                                                     : input_bridge__error(result);
    (void)dialog__message(BRUCE_DIALOG_ERROR, INPUT_BRIDGE__TITLE, why);
}

/* Each key picked is sent at once, with the modifiers, until Back. */
static void input_bridge__section(const input_bridge__section_t *section, uint8_t modifiers) {
    char names[40], title[64];
    input_bridge__modifier_names(modifiers, names, sizeof(names));
    snprintf(title, sizeof(title), "%s%s", names, section->label);
    bruce_dialog_choice_t choices[INPUT_BRIDGE__MAX_KEYS + 1] = {0};
    for (size_t i = 0; i < section->count; ++i) choices[i].label = section->keys[i].label;
    choices[section->count].label = "Back";
    size_t selected = 0;
    for (;;) {
        /* Says when nothing is connected yet, as the menu does. */
        input_bridge__state_t state = input_bridge__state();
        bool changed = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = input_bridge__poll,
            .poll_context = &state,
            .poll_interval_ms = 250,
            .out_poll_complete = &changed,
        };
        const char *shown = state.connected ? title
                            : s_bluetooth   ? "Pair with " BRUCE_BLUETOOTH_HID_DEVICE_NAME
                                            : INPUT_BRIDGE__TITLE ": waiting for a computer";
        if (dialog__choice_ex(shown, NULL, choices, section->count + 1, &selected, &options) != BRUCE_OK ||
            s_next_argc > 0)
            return;
        if (changed) continue;
        if (selected >= section->count) return;
        uint16_t key = section->keys[selected].key;
        if (key & INPUT_BRIDGE__MEDIA) input_bridge__media_key(key);
        else (void)input_bridge__tap(modifiers, (uint8_t)key);
    }
}

static bruce_result_t input_bridge__forward(uint8_t *ticked, bool typing);

/* Modifiers ticked here go with the next text or keys picked. With a built-in
 * keyboard they go with the next key typed, and Back returns to typing.
 * Returns false to leave the app. */
static bool input_bridge__menu(uint8_t *modifiers, bool typing) {
    enum { FIRST, MODIFIERS, SECTIONS = MODIFIERS + INPUT_BRIDGE__MODIFIERS, EXIT = SECTIONS + INPUT_BRIDGE__SECTIONS, COUNT = EXIT + 4 };
    size_t selected = 0;
    for (;;) {
        bruce_dialog_choice_t choices[COUNT] = {0};
        choices[FIRST].label = typing ? "Back to typing" : "Type text";
        for (size_t i = 0; i < INPUT_BRIDGE__MODIFIERS; ++i) {
            choices[MODIFIERS + i].label = s_modifiers[i];
            choices[MODIFIERS + i].right_text = (*modifiers & (1u << i)) ? "ON" : "OFF";
        }
        for (size_t i = 0; i < INPUT_BRIDGE__SECTIONS; ++i) choices[SECTIONS + i].label = s_sections[i].label;
        /* Some only at times; Exit stays last. */
        input_bridge__state_t state = input_bridge__state();
        size_t exit = EXIT, mouse = COUNT, forget = COUNT, text = COUNT;
        /* Without a keyboard of its own, text is typed on the screen. */
        if (typing && !input__has_keyboard()) choices[text = exit++].label = "Type text";
        if (!typing && (state.touch || state.plugged)) {
            choices[mouse = exit++].label = state.plugged ? "Use plugged-in devices" : "Mouse";
        }
        if (s_bluetooth) choices[forget = exit++].label = "Forget paired devices";
        choices[exit].label = "Exit";

        bool changed = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = input_bridge__poll,
            .poll_context = &state,
            .poll_interval_ms = 250,
            .out_poll_complete = &changed,
        };
        const char *title = state.connected ? INPUT_BRIDGE__TITLE
                            : s_bluetooth ? "Pair with " BRUCE_BLUETOOTH_HID_DEVICE_NAME
                                          : INPUT_BRIDGE__TITLE ": waiting for a computer";
        bruce_result_t result = dialog__choice_ex(title, NULL, choices, exit + 1, &selected, &options);
        if (s_next_argc > 0) return false;
        if (result == BRUCE_ERR_CANCELLED) return typing;
        if (result != BRUCE_OK || (!changed && selected == exit)) return false;
        if (changed) continue;
        if (typing && selected == FIRST) return true; /* With the ticked modifiers. */
        if (selected == mouse) {
            if (input_bridge__forward(modifiers, false) != BRUCE_OK) return false;
            continue;
        }
        if (selected == forget) {
            result = bluetooth_hid_device__forget();
            (void)dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, INPUT_BRIDGE__TITLE,
                                  result == BRUCE_OK ? "Forgotten. Remove Bruce on the other device too"
                                                     : input_bridge__error(result));
            continue;
        }
        if (selected >= MODIFIERS && selected < SECTIONS) {
            *modifiers ^= (uint8_t)(1u << (selected - MODIFIERS));
            continue;
        }
        uint8_t held = *modifiers;
        *modifiers = 0;
        if (selected >= SECTIONS && selected != text) {
            input_bridge__section(&s_sections[selected - SECTIONS], held);
        } else {
            input_bridge__type_text(held);
        }
    }
}

/* The key that was pressed on the built-in keyboard, undoing what the input
 * driver folded into the character. */
static bool input_bridge__key(const bruce_input_event_t *event, uint8_t *out_modifiers, uint8_t *out_key) {
    uint8_t modifiers = (uint8_t)event->x, shift = 0;
    if (event->value == -1) {
        /* A navigation key: its code may also be a character's. */
        switch (event->code) {
            case BRUCE_INPUT_CODE_BACK: *out_key = INPUT_BRIDGE__ESCAPE; break;
            case BRUCE_INPUT_CODE_UP: *out_key = 0x52; break;
            case BRUCE_INPUT_CODE_DOWN: *out_key = 0x51; break;
            case BRUCE_INPUT_CODE_LEFT: *out_key = 0x50; break;
            case BRUCE_INPUT_CODE_RIGHT: *out_key = 0x4f; break;
            case BRUCE_INPUT_CODE_DELETE: *out_key = 0x4c; break;
            /* On the built-in keyboard these are Ctrl chords. */
            case BRUCE_INPUT_CODE_PAGE_UP: *out_key = 0x4b; modifiers &= ~INPUT_BRIDGE__CTRL; break;
            case BRUCE_INPUT_CODE_PAGE_DOWN: *out_key = 0x4e; modifiers &= ~INPUT_BRIDGE__CTRL; break;
            default: return false;
        }
    } else if (event->code >= 0x01 && event->code <= 0x1a && event->code != '\b' && event->code != '\t' &&
               event->code != '\n') {
        *out_key = (uint8_t)(0x04 + event->code - 1); /* Ctrl+A..Z */
        modifiers |= BRUCE_HID_MOD_LCTRL;
    } else {
        if (event->code <= 0 || event->code > '~' || !usb__hid_text_key((char)event->code, &shift, out_key)) return false;
        /* The character says whether the computer needs Shift; the T-Deck's '1' doesn't. */
        if (event->code > ' ') modifiers &= ~INPUT_BRIDGE__SHIFT;
    }
    *out_modifiers = modifiers | shift;
    return true;
}

/* ---- Keys, touches and the mouse, passed on ------------------------------------ */

typedef struct {
    int buttons_y, right_x; /* The click buttons are below; the right one starts at right_x. */
    int scroll_x;           /* The scroll strip is right of it. */
    int scale;
    bool down, moved, scrolls, drags, on_button;
    int start_x, start_y, last_x, last_y;
    uint64_t pressed_ms, tapped_ms;
} input_bridge__pad_t;

static uint32_t input_bridge__draw(input_bridge__pad_t *pad, bool connected, const char *refused, uint8_t modifiers) {
    if (display__begin_frame() != BRUCE_OK) return 0;
    bruce_dialog_window_area_t area = {0};
    (void)dialog__draw_window(&area);
    int scale = display__ui_scale();
    int16_t char_width = 6, char_height = 8;
    (void)display__get_font_metrics(&char_width, &char_height);
    bool touch = input__has_touch();
    int row = char_height * scale * 2, strip = 0;
    if (touch) strip = area.height / 5 > row * 3 / 2 ? area.height / 5 : row * 3 / 2;
    pad->scale = scale;
    pad->buttons_y = area.y + area.height - strip;
    pad->right_x = area.x + area.width / 2;
    pad->scroll_x = area.x + area.width - area.width / 8;
    int centre = area.x + area.width / 2, y = area.y + (area.height - strip - row * 3) / 2;
    char next[48];
    input_bridge__modifier_names(modifiers, next, sizeof(next) - 16);
    if (next[0] != '\0') strcat(next, touch ? "key or click" : "key");
    else if (refused != NULL) snprintf(next, sizeof(next), "No %s: forget and pair again", refused);
    (void)display__set_text_size((float)scale);
    (void)display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
    (void)display__set_text_color(config__get_color_primary());
    const char *status = s_bluetooth ? (connected ? "Connected over Bluetooth" : "Pair with " BRUCE_BLUETOOTH_HID_DEVICE_NAME)
                                     : (connected ? "Connected to the computer" : "Waiting for a computer");
    (void)display__draw_centre_string(status, (int16_t)centre, (int16_t)y);
    (void)display__set_text_color(config__get_color_text());
    (void)display__draw_centre_string(next, (int16_t)centre, (int16_t)(y + row));
    bruce_display_color_t muted = config__get_color_text_muted();
    (void)display__set_text_color(muted);
    (void)display__draw_centre_string("Select button: menu", (int16_t)centre, (int16_t)(y + row * 2));
    if (touch) {
        int16_t top = (int16_t)pad->buttons_y, label = (int16_t)(top + (strip - row / 2) / 2);
        (void)display__draw_line((int16_t)area.x, top, (int16_t)(area.x + area.width - 1), top, muted);
        (void)display__draw_line((int16_t)pad->right_x, top, (int16_t)pad->right_x, (int16_t)(top + strip - 1), muted);
        (void)display__draw_line((int16_t)pad->scroll_x, (int16_t)area.y, (int16_t)pad->scroll_x, top, muted);
        (void)display__draw_centre_string("Left", (int16_t)(area.x + area.width / 4), label);
        (void)display__draw_centre_string("Right", (int16_t)(area.x + area.width * 3 / 4), label);
    }
    (void)display__present();
    return display__is_epaper() ? 0 : area.refresh_interval_ms;
}

/* Ticked modifiers are held during the click (Ctrl+click). */
static bruce_result_t input_bridge__click(uint8_t button, uint8_t *ticked) {
    if (*ticked != 0) (void)input_bridge__report(*ticked, NULL);
    bruce_result_t result = input_bridge__mouse(button, 0, 0, 0);
    bruce_result_t released = input_bridge__mouse(0, 0, 0, 0);
    if (*ticked != 0) (void)input_bridge__report(0, NULL);
    *ticked = 0;
    return result != BRUCE_OK ? result : released;
}

/* Fast movements go further, as on a laptop. */
static int input_bridge__pad_speed(int moved) { return moved * (moved > 6 || moved < -6 ? 3 : 2); }

/* One finger: moving it moves the pointer, or scrolls in the right strip; a
 * tap clicks, a long one right-clicks, and a tap then a move drags. The
 * buttons click on release: a swipe up from the bottom edge starts on them. */
static bruce_result_t input_bridge__touch(input_bridge__pad_t *pad, const bruce_input_event_t *event, uint8_t *ticked) {
    if (event->action == BRUCE_INPUT_PRESS) {
        pad->down = true;
        pad->moved = pad->drags = false;
        pad->on_button = event->y >= pad->buttons_y;
        pad->scrolls = event->x >= pad->scroll_x;
        pad->start_x = pad->last_x = event->x;
        pad->start_y = pad->last_y = event->y;
        pad->pressed_ms = event->timestamp_ms;
        return BRUCE_OK;
    }
    if (!pad->down) return BRUCE_OK;
    bruce_result_t result = BRUCE_OK;
    int still = INPUT_BRIDGE__STILL_PX * pad->scale;
    if (!pad->moved && (abs(event->x - pad->start_x) > still || abs(event->y - pad->start_y) > still)) {
        pad->moved = true;
        pad->last_x = event->x;
        pad->last_y = event->y;
        pad->drags = !pad->scrolls && pad->tapped_ms != 0 &&
                     pad->pressed_ms - pad->tapped_ms < INPUT_BRIDGE__TAP_DRAG_MS;
        if (pad->drags && !pad->on_button) result = input_bridge__mouse(INPUT_BRIDGE__LEFT, 0, 0, 0);
    }
    int dx = event->x - pad->last_x, dy = event->y - pad->last_y;
    if (pad->moved && !pad->on_button && pad->scrolls) {
        int steps = dy / (INPUT_BRIDGE__SCROLL_PX * pad->scale);
        if (steps != 0) result = input_bridge__mouse(0, 0, 0, -steps);
        pad->last_y += steps * INPUT_BRIDGE__SCROLL_PX * pad->scale;
    } else if (pad->moved && !pad->on_button && (dx != 0 || dy != 0)) {
        result = input_bridge__mouse(
            pad->drags ? INPUT_BRIDGE__LEFT : 0, input_bridge__pad_speed(dx), input_bridge__pad_speed(dy), 0
        );
        pad->last_x = event->x;
        pad->last_y = event->y;
    }
    if (event->action != BRUCE_INPUT_RELEASE) return result;

    pad->down = false;
    pad->tapped_ms = 0;
    if (pad->on_button) {
        if (!pad->moved) result = input_bridge__click(pad->start_x < pad->right_x ? INPUT_BRIDGE__LEFT : INPUT_BRIDGE__RIGHT, ticked);
    } else if (pad->moved) {
        if (pad->drags) result = input_bridge__mouse(0, 0, 0, 0);
    } else if (event->timestamp_ms - pad->pressed_ms >= INPUT_BRIDGE__HOLD_MS) {
        result = input_bridge__click(INPUT_BRIDGE__RIGHT, ticked);
    } else {
        pad->tapped_ms = event->timestamp_ms;
        result = input_bridge__click(INPUT_BRIDGE__LEFT, ticked);
    }
    return result;
}

static void input_bridge__release_all(void) {
    (void)input_bridge__report(0, NULL);
    (void)input_bridge__mouse(0, 0, 0, 0);
    static const hid__gamepad_t released;
    if (memcmp(&s_gamepad, &released, sizeof(released)) != 0) {
        s_gamepad = released;
        input_bridge__send_gamepad();
    }
}

/* The remote listener injects button events for local navigation. */
static bool input_bridge__bluetooth_remote(const bruce_input_event_t *event) {
    bruce_process_snapshot_t source;
    return s_bluetooth && event->source_process_id != BRUCE_PROCESS_ID_INVALID &&
           process__snapshot(event->source_process_id, &source) == BRUCE_OK &&
           source.built_in && strcmp(source.name, "remote") == 0;
}

static bruce_result_t input_bridge__forward_loop(uint8_t *ticked, bool typing) {
    bool redraw = true, background = false, sticks_moved = false;
    const char *refused = NULL;
    input_bridge__state_t drawn = {0};
    uint64_t drawn_at = 0, connected_at = runtime__now();
    uint32_t refresh_ms = 0;
    uint8_t buttons = 0; /* Held on the mouse plugged in. */
    input_bridge__pad_t pad = {0};
    (void)input__flush();
    while (s_bluetooth || usb__mode() == BRUCE_USB_MODE_HID) {
        if (input_bridge__restarting()) return BRUCE_ERR_CANCELLED;
        input_bridge__state_t state = input_bridge__state();
        uint64_t now = runtime__now();
        if (state.connected != drawn.connected) connected_at = now;
        if (!state.connected || now - connected_at < INPUT_BRIDGE__SETUP_MS) {
            s_mouse_refused = s_gamepad_refused = false;
        }
        /* Paired before Bruce was one too: it has to look again. */
        const char *refuses = s_mouse_refused ? "mouse" : s_gamepad_refused ? "gamepad" : NULL;
        if (refuses != refused) redraw = true;
        refused = refuses;
        if (display__viewport_changed() || state.connected != drawn.connected || state.touch != drawn.touch) redraw = true;
        if (redraw || (refresh_ms > 0 && now - drawn_at >= refresh_ms)) {
            refresh_ms = input_bridge__draw(&pad, state.connected, refused, *ticked);
            drawn_at = now;
            drawn = state;
            redraw = false;
        }

        bruce_input_event_t event;
        bruce_result_t result = input__read(&event, sticks_moved ? 0 : 100);
        if (result == BRUCE_ERR_TIMEOUT) {
            /* Every axis that moved is in: one report for all. */
            if (sticks_moved) input_bridge__send_gamepad();
            sticks_moved = false;
            continue;
        }
        if (result == BRUCE_ERR_NOT_FOREGROUND) {
            if (!background) input_bridge__release_all(); /* The releases go to another app. */
            background = redraw = true;
            sticks_moved = false;
            pad.down = false;
            buttons = 0;
            if (runtime__delay(50) != BRUCE_OK) return BRUCE_ERR_CANCELLED;
            continue;
        }
        if (result != BRUCE_OK) return result;
        background = false;

        uint8_t modifiers, key, before = *ticked;
        bool pressed = event.action == BRUCE_INPUT_PRESS;
        /* The button only: Enter has the same code, as a key. */
        bool menu = pressed && event.type == BRUCE_INPUT_BUTTON && event.code == BRUCE_INPUT_CODE_SELECT;
        if (menu && input_bridge__bluetooth_remote(&event)) {
            if (state.connected) {
                (void)input_bridge__tap(*ticked, INPUT_BRIDGE__ENTER);
                *ticked = 0;
            }
            menu = false;
        } else if (event.type == BRUCE_INPUT_TOUCH) {
            (void)input_bridge__touch(&pad, &event, ticked);
        } else if (event.type == BRUCE_INPUT_MOUSE) {
            buttons = (uint8_t)event.value;
            (void)input_bridge__mouse(buttons, event.x, event.y, 0);
        } else if (event.type == BRUCE_INPUT_ENCODER) {
            int wheel = event.code == BRUCE_INPUT_CODE_UP ? 1 : event.code == BRUCE_INPUT_CODE_DOWN ? -1 : 0;
            if (pressed && wheel != 0) (void)input_bridge__mouse(buttons, 0, 0, wheel);
        } else if (input_bridge__gamepad(&event)) {
            sticks_moved = event.action == BRUCE_INPUT_CHANGE;
            if (!sticks_moved) input_bridge__send_gamepad();
        } else if (event.type == BRUCE_INPUT_BUTTON && event.code == BRUCE_INPUT_CODE_BACK) {
            if (input_bridge__bluetooth_remote(&event)) {
                if (pressed && state.connected) input_bridge__media_key(INPUT_BRIDGE__AC_BACK);
            } else {
                (void)input_bridge__report(
                    pressed ? *ticked : 0, pressed ? (const uint8_t[6]){INPUT_BRIDGE__ESCAPE} : NULL
                );
                if (pressed) *ticked = 0;
            }
        } else if (event.type == BRUCE_INPUT_KEY && event.action == BRUCE_INPUT_RELEASE) {
            (void)input_bridge__report(0, NULL);
        } else if (event.type == BRUCE_INPUT_KEY && pressed && input_bridge__key(&event, &modifiers, &key)) {
            /* Held until it is released, so the computer repeats it. */
            (void)input_bridge__report(modifiers | *ticked, (const uint8_t[6]){key});
            *ticked = 0;
        }
        if (*ticked != before) redraw = true;
        if (!menu) continue;

        input_bridge__release_all();
        if (!typing) return BRUCE_OK;
        (void)input__capture_mouse(false); /* It points in the menu. */
        if (!input_bridge__menu(ticked, true)) return BRUCE_ERR_CANCELLED;
        (void)input__capture_mouse(true);
        (void)input__flush();
        pad.down = sticks_moved = false;
        buttons = 0;
        redraw = true;
    }
    return BRUCE_ERR_CANCELLED;
}

/* Passes keys, touches, a mouse and a gamepad on to the other device. The Select button
 * opens the menu, or returns to it when not `typing`: BRUCE_OK then, and
 * BRUCE_ERR_CANCELLED to leave the app. */
static bruce_result_t input_bridge__forward(uint8_t *ticked, bool typing) {
    (void)input__capture_mouse(true);
    bruce_result_t result = input_bridge__forward_loop(ticked, typing);
    (void)input__capture_mouse(false);
    return result;
}

static bool input_bridge__next(void);

static bruce_result_t input_bridge__run(void) {
    bruce_result_t result;
    do {
        uint8_t ticked = 0;
        /* Keys, from Bruce's own keyboard or one connected to it, go straight
         * through; the Select button opens the menu. */
        if (s_keys != NULL) {
            input_bridge__section(s_keys, 0);
            result = BRUCE_OK;
        } else {
            result = input_bridge__forward(&ticked, true);
        }
        input_bridge__release_all();
    } while ((result == BRUCE_OK || result == BRUCE_ERR_CANCELLED) && input_bridge__next());
    return result == BRUCE_ERR_CANCELLED ? BRUCE_OK : result;
}

static bruce_result_t input_bridge__run_bluetooth(void) {
    bruce_result_t result = bluetooth_hid_device__start();
    if (result != BRUCE_OK) return result;
    (void)device__prevent_sleep(true); /* Asleep, it would lose the connection. */
    result = input_bridge__run();
    bluetooth_hid_device__stop();
    (void)device__prevent_sleep(false);
    return result;
}

static bruce_result_t input_bridge__run_usb(void) {
    bruce_usb_mode_t before = usb__mode();
    bruce_result_t result = before == BRUCE_USB_MODE_HID ? BRUCE_OK : usb__set_mode(BRUCE_USB_MODE_HID);
    if (result != BRUCE_OK) return result;
    result = input_bridge__run();
    if (before != BRUCE_USB_MODE_HID && usb__mode() == BRUCE_USB_MODE_HID) (void)usb__set_mode(before);
    return result;
}

/* Asks only when the board can do both. False to leave. */
static bool input_bridge__choose(void) {
    bool usb = usb__mode_supported(BRUCE_USB_MODE_HID);
    s_bluetooth = bluetooth_hid_device__is_supported();
    if (!usb || !s_bluetooth) return true;
    static const bruce_dialog_choice_t choices[] = {
        {.label = "Bluetooth", .icon_name = "bluetooth"}, {.label = "USB", .icon_name = "usb"}, {.label = "Back"},
    };
    size_t selected = 0;
    bruce_result_t result = dialog__choice_ex(INPUT_BRIDGE__TITLE, NULL, choices, 3, &selected, BRUCE_DIALOG_WINDOW);
    s_bluetooth = selected == 0;
    return result == BRUCE_OK && selected < 2;
}

static const input_bridge__section_t *input_bridge__find_section(const char *id) {
    for (size_t i = 0; id != NULL && i < INPUT_BRIDGE__SECTIONS; ++i) {
        if (strcmp(s_sections[i].id, id) == 0) return &s_sections[i];
    }
    return NULL;
}

static int input_bridge__usage(bool asked) {
    stdio__printf(
        "Usage: input_bridge [usb|bluetooth|bt] [--keys SECTION]\n"
        "Keyboard and mouse for a computer, phone or tablet over USB or Bluetooth.\n"
        "Over Bluetooth also what is plugged into Bruce in USB Host mode: a keyboard, mouse or gamepad.\n"
        "  -k, --keys SECTION  Show only these keys: letters, symbols, special,\n"
        "                      navigation, function, numpad or media\n"
    );
    return asked ? BRUCE_OK : BRUCE_ERR_INVALID_ARGUMENT;
}

/* Takes the arguments; `over` is NULL when they don't say USB or Bluetooth. */
static bruce_result_t input_bridge__parse(int argc, char *const *argv, const char **over) {
    *over = NULL;
    s_keys = NULL;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) return BRUCE_ERR_CANCELLED;
        if (strcmp(arg, "--keys") == 0 || strcmp(arg, "-k") == 0) {
            s_keys = input_bridge__find_section(i + 1 < argc ? argv[++i] : NULL);
            if (s_keys == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
        } else if (*over == NULL && (strcmp(arg, "usb") == 0 || strcmp(arg, "bluetooth") == 0 || strcmp(arg, "bt") == 0)) {
            *over = arg;
        } else {
            return BRUCE_ERR_INVALID_ARGUMENT;
        }
    }
    input_bridge__join(argc, argv, s_args, sizeof(s_args));
    return BRUCE_OK;
}

/* Sets USB or Bluetooth as `over` says, else asks. False to leave. */
static bool input_bridge__transport(const char *over) {
    if (over == NULL) return input_bridge__choose();
    s_bluetooth = over[0] == 'b';
    return true;
}

/* Takes a later start's arguments. True to reopen over the same transport;
 * false to leave, or with s_switch set to start the other one. */
static bool input_bridge__next(void) {
    int argc = s_next_argc;
    if (argc == 0) return false;
    s_next_argc = 0;
    bool bluetooth = s_bluetooth;
    const char *over = NULL;
    if (input_bridge__parse(argc, s_next_argv, &over) != BRUCE_OK || !input_bridge__transport(over)) return false;
    s_switch = s_bluetooth != bluetooth;
    return !s_switch;
}

/* "input_bridge [usb|bluetooth|bt] [--keys SECTION]" */
int input_bridge_app_main(int argc, char **argv) {
    if (argc > 0 && strcmp(argv[0], "usbkeyboard") == 0) {
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
                stdio__printf("usbkeyboard is input_bridge usb.\n");
                return input_bridge__usage(true);
            }
        }
        /* The alias, as the one instance of "input_bridge". */
        int process = app_runner__run("input_bridge", "usb", BRUCE_LAUNCH_FOREGROUND);
        return process < 0 ? process : BRUCE_OK;
    }
    const char *over = NULL;
    s_next_argc = 0;
    s_switch = false;
    bruce_result_t parsed = input_bridge__parse(argc, argv, &over);
    if (parsed != BRUCE_OK) return input_bridge__usage(parsed == BRUCE_ERR_CANCELLED);
    if (!input_bridge__transport(over)) return BRUCE_OK;
    bruce_result_t result;
    do {
        s_switch = false;
        result = s_bluetooth ? input_bridge__run_bluetooth() : input_bridge__run_usb();
    } while (s_switch && result == BRUCE_OK);
    if (result != BRUCE_OK && result != BRUCE_ERR_CANCELLED) {
        (void)dialog__message(BRUCE_DIALOG_ERROR, INPUT_BRIDGE__TITLE, input_bridge__error(result));
    }
    return result;
}
