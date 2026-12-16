#include "ir_learn.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/app_runner.h"
#include "core_sdk/dialog.h"
#include "core_sdk/icon.h"
#include "core_sdk/display.h"
#include "core_sdk/input.h"
#include "core_sdk/ir.h"
#include "core_sdk/memory.h"
#include "core_sdk/notification.h"
#include "core_sdk/process.h"
#include "core_sdk/storage.h"

#define IR_LEARN__TITLE "Learn remote"
#define IR_LEARN__DIR "/BruceIR"
#define IR_LEARN__MAX 32            /* Buttons learned at once. */
#define IR_LEARN__RECORD_SIZE 8192u /* One raw signal, as text. */
#define IR_LEARN__POLL_MS 50
#define IR_LEARN__NAME_MAX 32
#define IR_LEARN__CONTROLS 3 /* Rows above the buttons: Save, Template, Skip. */

/* A device's buttons, to name what's learned by as it's pressed. */
static const char *const s_ir_learn__tv_buttons[] = {
    "POWER", "UP",   "DOWN",     "LEFT",    "RIGHT", "OK",   "SOURCES", "VOL+",  "VOL-", "CHA+",
    "CHA-",  "MUTE", "SETTINGS", "NETFLIX", "HOME",  "BACK", "EXIT",    "SMART", "1",    "2",
    "3",     "4",    "5",        "6",       "7",     "8",    "9",       "0",
};
static const char *const s_ir_learn__ac_buttons[] = {
    "POWER",
    "TEMP+",
    "TEMP-",
    "SPEED",
    "SWING",
    "SWING+",
    "SWING-",
    "JET",
    "UP",
    "DOWN",
    "MODE",
};
static const char *const s_ir_learn__fan_buttons[] = {
    "POWER",
    "SPEED+",
    "SPEED-",
    "MODE",
    "TIMER",
    "SWING",
    "OSCILLATE",
    "UP",
    "DOWN",
    "LIGHT",
    "ION",
    "SLEEP",
};
static const char *const s_ir_learn__sound_buttons[] = {
    "POWER",    "UP",   "DOWN", "LEFT", "RIGHT",      "OK",   "SOURCES", "VOL+", "VOL-",    "MUTE",
    "SETTINGS", "BACK", "EQ",   "REC",  "PLAY-PAUSE", "STOP", "NEXT",    "PREV", "SHUFFLE", "REPEAT",
};
static const char *const s_ir_learn__led_buttons[] = {
    "ON",       "OFF",    "BRIGHTNESS+", "BRIGHTNESS-", "RED",       "GREEN",
    "BLUE",     "WHITE",  "ORANGE",      "PEA_GREEN",   "DARK_BLUE", "DARK_YELLOW",
    "CYAN",     "PURPLE", "YELLOW",      "LIGHT_BLUE",  "MAGENTA",   "LIGHT_YELLOW",
    "SKY_BLUE", "ROSE",   "MODE_FLASH",  "MODE_STROBE", "MODE_FADE", "MODE_SMOOTH",
};


/* A template button's icon, by its name; the colors and modes of an LED
 * strip's fall back to a bulb. */
static const struct {
    const char *name;
    const char *icon;
} s_icons[] = {
    {"POWER", "power"},           {"ON", "lightbulb"},
    {"OFF", "power"},             {"UP", "arrow-up-bold"},
    {"DOWN", "arrow-down-bold"},  {"LEFT", "arrow-left-bold"},
    {"RIGHT", "arrow-right-bold"}, {"OK", "keyboard-return"},
    {"SOURCES", "view-list"},     {"VOL+", "volume-high"},
    {"VOL-", "volume-low"},       {"MUTE", "volume-off"},
    {"CHA+", "arrow-up"},         {"CHA-", "arrow-down"},
    {"SETTINGS", "cog"},          {"NETFLIX", "video-3d"},
    {"HOME", "apps"},             {"BACK", "arrow-left"},
    {"EXIT", "close"},            {"SMART", "web"},
    {"TEMP+", "thermometer"},     {"TEMP-", "thermometer"},
    {"SPEED", "pinwheel"},        {"SPEED+", "pinwheel"},
    {"SPEED-", "pinwheel"},       {"SWING", "arrow-up-down"},
    {"SWING+", "arrow-up"},       {"SWING-", "arrow-down"},
    {"JET", "fast-forward"},      {"MODE", "rotate"},
    {"TIMER", "timer-outline"},   {"OSCILLATE", "arrow-left-right"},
    {"LIGHT", "lightbulb"},       {"ION", "weather-lightning"},
    {"SLEEP", "sleep"},           {"EQ", "chart-bar"},
    {"REC", "record"},            {"PLAY-PAUSE", "play-pause"},
    {"STOP", "stop"},             {"NEXT", "skip-next"},
    {"PREV", "skip-previous"},    {"SHUFFLE", "arrow-left-right"},
    {"REPEAT", "replay"},         {"BRIGHTNESS+", "brightness"},
    {"BRIGHTNESS-", "brightness"}, {"MODE_FLASH", "weather-lightning"},
    {"MODE_STROBE", "weather-lightning"}, {"MODE_FADE", "brightness"},
    {"MODE_SMOOTH", "brightness"},
};

static const char *ir_learn__icon_for(const char *name, bool led_strip) {
    for (size_t i = 0; i < sizeof(s_icons) / sizeof(s_icons[0]); ++i) {
        if (strcmp(s_icons[i].name, name) == 0) return s_icons[i].icon;
    }
    if (name[0] >= '0' && name[0] <= '9') return "dialpad";
    return led_strip ? "lightbulb" : NULL;
}

typedef struct {
    const char *label;
    const char *const *names;
    size_t count;
} ir_learn__template_t;

#define IR_LEARN__TEMPLATE(label, names) {label, names, sizeof(names) / sizeof(names[0])}
static const ir_learn__template_t s_templates[] = {
    IR_LEARN__TEMPLATE("TV", s_ir_learn__tv_buttons),
    IR_LEARN__TEMPLATE("AC", s_ir_learn__ac_buttons),
    IR_LEARN__TEMPLATE("Fan", s_ir_learn__fan_buttons),
    IR_LEARN__TEMPLATE("Sound", s_ir_learn__sound_buttons),
    IR_LEARN__TEMPLATE("LED strip", s_ir_learn__led_buttons),
};
#define IR_LEARN__TEMPLATE_COUNT (sizeof(s_templates) / sizeof(s_templates[0]))

typedef struct {
    char *record; /* Its lines after "name:", as an .ir file holds them. */
    char name[IR_LEARN__NAME_MAX];
    const char *icon; /* A template's, saved with it; NULL: none. */
    char times[8];    /* "x3": pressed again. */
    uint16_t repeats;
    bool raw;
} ir_learn__button_t;

/* On the heap: the dialog's poll runs deep under the app's small stack. */
typedef struct {
    ir_learn__button_t buttons[IR_LEARN__MAX];
    size_t count;
    char *heard;                   /* ir__listen_take()'s, IR_LEARN__RECORD_SIZE. */
    const ir_learn__template_t *template; /* NULL: Custom, named after their code. */
    size_t template_next;
    size_t raw_number;
    size_t last;   /* The button heard last, to highlight; IR_LEARN__MAX: none new. */
    bool listening;
    bruce_dialog_choice_t choices[IR_LEARN__CONTROLS + IR_LEARN__MAX];
    char save_label[32], template_label[32], skip_label[IR_LEARN__NAME_MAX + 8];
    char message[64];
} ir_learn__t;

/* ---- Listening ---- */

static bool ir_learn__listen(ir_learn__t *learn, bool on) {
    if (on == learn->listening) return true;
    if (on) learn->listening = ir__listen_start() == BRUCE_OK;
    else learn->listening = ir__listen_stop() != BRUCE_OK && learn->listening;
    return learn->listening == on;
}

/* Raw timings alike within a quarter: the same button again. */
static bool ir_learn__raw_alike(const char *a, const char *b) {
    a = strstr(a, "data:");
    b = strstr(b, "data:");
    if (a == NULL || b == NULL) return false;
    a += 5;
    b += 5;
    for (;;) {
        char *a_end = NULL, *b_end = NULL;
        unsigned long x = strtoul(a, &a_end, 10), y = strtoul(b, &b_end, 10);
        bool a_more = a_end != a, b_more = b_end != b;
        if (!a_more || !b_more) return a_more == b_more;
        unsigned long high = x > y ? x : y, low = x > y ? y : x;
        if (high - low > high / 4u + 60u) return false;
        a = a_end;
        b = b_end;
    }
}

/* The record's own lines, from after its "name:" line to its closing '#'. */
static char *ir_learn__record_of(const char *file) {
    const char *name = strstr(file, "name:");
    const char *start = name != NULL ? strchr(name, '\n') : NULL;
    if (start == NULL) return NULL;
    start++;
    const char *end = strstr(start, "\n#");
    size_t length = end != NULL ? (size_t)(end - start) + 1u : strlen(start);
    char *record = memory__malloc(length + 1u);
    if (record == NULL) return NULL;
    memcpy(record, start, length);
    record[length] = '\0';
    return record;
}

static void ir_learn__name_new(ir_learn__t *learn, ir_learn__button_t *button) {
    if (learn->template != NULL && learn->template_next < learn->template->count) {
        snprintf(button->name, sizeof(button->name), "%s", learn->template->names[learn->template_next++]);
        bool led_strip = learn->template->names == s_ir_learn__led_buttons;
        button->icon = ir_learn__icon_for(button->name, led_strip);
        if (learn->template_next == learn->template->count) learn->template = NULL;
        return;
    }
    const char *value = strstr(button->record, "value:");
    const char *protocol = strstr(button->record, "protocol:");
    if (button->raw || value == NULL || protocol == NULL) {
        snprintf(button->name, sizeof(button->name), "RAW %u", (unsigned)++learn->raw_number);
        return;
    }
    char protocol_name[12] = "", code[17] = ""; /* At most 11 + 1 + 16 + NUL: fits a name. */
    (void)sscanf(protocol + 9, " %11s", protocol_name);
    (void)sscanf(value + 6, " %16s", code);
    snprintf(button->name, sizeof(button->name), "%s %s", protocol_name, code);
}

/* A signal heard: a button pressed again, or a new one. */
static void ir_learn__add(ir_learn__t *learn, const char *file) {
    char *record = ir_learn__record_of(file);
    if (record == NULL) return;
    bool raw = strstr(record, "type: raw") != NULL;
    for (size_t i = 0; i < learn->count; ++i) {
        ir_learn__button_t *button = &learn->buttons[i];
        bool same = button->raw == raw && (raw ? ir_learn__raw_alike(button->record, record)
                                               : strcmp(button->record, record) == 0);
        if (!same) continue;
        memory__free(record);
        button->repeats++;
        snprintf(button->times, sizeof(button->times), "x%u", (unsigned)(button->repeats + 1u));
        learn->last = i;
        return;
    }
    if (learn->count == IR_LEARN__MAX) {
        memory__free(record);
        return;
    }
    ir_learn__button_t *button = &learn->buttons[learn->count];
    *button = (ir_learn__button_t){.record = record, .raw = raw};
    ir_learn__name_new(learn, button);
    learn->last = learn->count++;
}

/* The dialog's poll: closes it to show a signal heard. */
static bruce_result_t ir_learn__poll(void *context, bool *out_complete) {
    ir_learn__t *learn = context;
    if (ir__listen_take(learn->heard, IR_LEARN__RECORD_SIZE) != BRUCE_OK) return BRUCE_OK;
    ir_learn__add(learn, learn->heard); /* Sets `last`, unless the list is full. */
    *out_complete = learn->last != IR_LEARN__MAX;
    return BRUCE_OK;
}

/* ---- Saving ---- */

static bruce_result_t ir_learn__write(bruce_file_id_t file, const char *text) {
    size_t length = strlen(text), written = 0;
    bruce_result_t result = storage__write(file, text, length, &written);
    return result == BRUCE_OK && written != length ? BRUCE_ERR_IO : result;
}

/* The buttons into a new file in /BruceIR, in the order learned. */
static bruce_result_t ir_learn__save_file(const ir_learn__t *learn, char *path, size_t path_size) {
    (void)storage__mkdir(IR_LEARN__DIR);
    bool exists = true;
    for (int n = 1; exists && n < 1000; ++n) {
        snprintf(path, path_size, "%s/learned_%d.ir", IR_LEARN__DIR, n);
        if (storage__exists(path, &exists) != BRUCE_OK) return BRUCE_ERR_IO;
    }
    if (exists) return BRUCE_ERR_RESOURCE_LIMIT;
    bruce_file_id_t file = BRUCE_FILE_ID_INVALID;
    bruce_result_t result =
        storage__open(path, BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE | BRUCE_STORAGE_OPEN_TRUNCATE, &file);
    if (result != BRUCE_OK) return result;
    result = ir_learn__write(file, "Filetype: IR signals file\nVersion: 1\n");
    for (size_t i = 0; i < learn->count && result == BRUCE_OK; ++i) {
        const ir_learn__button_t *button = &learn->buttons[i];
        char head[IR_LEARN__NAME_MAX + BRUCE_ICON_NAME_MAX + 24];
        if (button->icon != NULL) snprintf(head, sizeof(head), "#\nname: %s\nicon: %s\n", button->name, button->icon);
        else snprintf(head, sizeof(head), "#\nname: %s\n", button->name);
        result = ir_learn__write(file, head);
        if (result == BRUCE_OK) result = ir_learn__write(file, button->record);
    }
    bruce_result_t closed = storage__close(file);
    if (result == BRUCE_OK) result = closed;
    if (result != BRUCE_OK) (void)storage__remove(path);
    return result;
}

/* The remote app puts them into a remote, keeps the file, or on Cancel
 * deletes it: false then. */
static bool ir_learn__to_remote(const char *path) {
    static const bruce_environment_variable_t gui_env[] = {{.name = "GUI", .value = "1"}};
    char arg[BRUCE_STORAGE_PATH_MAX + 16];
    snprintf(arg, sizeof(arg), "import \"%s\"", path);
    int process = app_runner__run_with_environment("remote", arg, BRUCE_LAUNCH_FOREGROUND, gui_env, 1);
    if (process <= 0) {
        char text[BRUCE_STORAGE_PATH_MAX + 8];
        snprintf(text, sizeof(text), "Saved %s", path);
        (void)dialog__message(BRUCE_DIALOG_SUCCESS, IR_LEARN__TITLE, text);
        return true;
    }
    bool kept = true;
    bruce_process_status_t status = {0};
    (void)process__wait((bruce_process_id_t)process, UINT32_MAX);
    if (process__wait_status((bruce_process_id_t)process, 0, &status) == BRUCE_OK) {
        kept = !(status.reason == BRUCE_PROCESS_EXITED && status.exit_code == BRUCE_ERR_CANCELLED);
    }
    (void)display__await_redraw();
    (void)input__flush();
    return kept;
}

static void ir_learn__remove(ir_learn__t *learn, size_t index);

/* Saved: the list starts over. */
static void ir_learn__save(ir_learn__t *learn) {
    char path[BRUCE_STORAGE_PATH_MAX];
    bruce_result_t result = ir_learn__save_file(learn, path, sizeof(path));
    if (result != BRUCE_OK) {
        char text[64];
        snprintf(text, sizeof(text), "Saving failed: %s", result__to_string(result));
        (void)dialog__message(BRUCE_DIALOG_ERROR, IR_LEARN__TITLE, text);
        return;
    }
    /* Cancelled: still listed, to save another way. */
    if (!ir_learn__to_remote(path)) return;
    while (learn->count > 0) ir_learn__remove(learn, learn->count - 1);
    learn->raw_number = 0;
}

/* ---- One button ---- */

static void ir_learn__remove(ir_learn__t *learn, size_t index) {
    memory__free(learn->buttons[index].record);
    memmove(&learn->buttons[index], &learn->buttons[index + 1], (learn->count - index - 1) * sizeof(learn->buttons[0]));
    learn->count--;
}

static void ir_learn__button(ir_learn__t *learn, size_t index) {
    enum { TEST, RENAME, VIEW, DELETE, BACK };
    ir_learn__button_t *button = &learn->buttons[index];
    const bruce_dialog_choice_t choices[] = {
        [TEST] = {.label = "Test", .icon_name = "send"},
        [RENAME] = {.label = "Rename", .icon_name = "pencil"},
        [VIEW] = {.label = "View signal"},
        [DELETE] = {.label = "Delete", .icon_name = "delete"},
        [BACK] = {.label = "Back"},
    };
    size_t selected = TEST;
    if (dialog__choice_ex(button->name, NULL, choices, sizeof(choices) / sizeof(choices[0]), &selected,
                          BRUCE_DIALOG_WINDOW) != BRUCE_OK) {
        return;
    }
    switch (selected) {
    case TEST: {
        bruce_result_t result = ir__transmit_record(button->record, 0);
        if (result == BRUCE_OK) {
            (void)notification__post(&(bruce_notification_t){
                .icon = "remote-tv", .title = "Sent", .text = button->name, .duration_ms = 1000
            });
        } else {
            char text[64];
            snprintf(text, sizeof(text), "Sending failed: %s", result__to_string(result));
            (void)dialog__message(BRUCE_DIALOG_ERROR, IR_LEARN__TITLE, text);
        }
        break;
    }
    case RENAME: {
        char typed[IR_LEARN__NAME_MAX];
        if (dialog__text_input("Rename", "Button name", button->name, false, typed, sizeof(typed)) == BRUCE_OK &&
            typed[0] != '\0') {
            snprintf(button->name, sizeof(button->name), "%s", typed);
        }
        break;
    }
    case VIEW: (void)dialog__message(BRUCE_DIALOG_INFO, button->name, button->record); break;
    case DELETE: ir_learn__remove(learn, index); break;
    default: break;
    }
}

static void ir_learn__pick_template(ir_learn__t *learn) {
    bruce_dialog_choice_t choices[IR_LEARN__TEMPLATE_COUNT + 1];
    choices[0] = (bruce_dialog_choice_t){.label = "Custom"};
    for (size_t i = 0; i < IR_LEARN__TEMPLATE_COUNT; ++i) {
        choices[i + 1] = (bruce_dialog_choice_t){.label = s_templates[i].label};
    }
    size_t selected = learn->template != NULL ? (size_t)(learn->template - s_templates) + 1 : 0;
    if (dialog__choice_ex("Template", "Names the buttons as they're pressed", choices,
                          IR_LEARN__TEMPLATE_COUNT + 1, &selected, BRUCE_DIALOG_WINDOW) != BRUCE_OK) {
        return;
    }
    learn->template = selected == 0 ? NULL : &s_templates[selected - 1];
    learn->template_next = 0;
}

/* ---- The list ---- */

static bool ir_learn__may_leave(const ir_learn__t *learn) {
    if (learn->count == 0) return true;
    const bruce_dialog_choice_t choices[] = {{.label = "Leave", .icon_name = "delete"}, {.label = "Stay"}};
    char text[64];
    snprintf(text, sizeof(text), "%u learned button(s) aren't saved.", (unsigned)learn->count);
    size_t selected = 1;
    return dialog__choice_ex(IR_LEARN__TITLE, text, choices, 2, &selected, BRUCE_DIALOG_WINDOW) == BRUCE_OK &&
           selected == 0;
}

static bruce_result_t ir_learn__loop(ir_learn__t *learn) {
    enum { SAVE, TEMPLATE, SKIP };
    size_t selected = 0;
    bool keep_input = false;
    for (;;) {
        if (!learn->listening && !ir_learn__listen(learn, true)) {
            (void)dialog__message(BRUCE_DIALOG_ERROR, IR_LEARN__TITLE, "Could not start the IR receiver");
            return BRUCE_ERR_IO;
        }
        /* Controls first: the list grows below them. */
        int ids[IR_LEARN__CONTROLS];
        size_t n = 0;
        if (learn->count > 0) {
            snprintf(learn->save_label, sizeof(learn->save_label), "Save (%u)", (unsigned)learn->count);
            ids[n] = SAVE;
            learn->choices[n++] = (bruce_dialog_choice_t){.label = learn->save_label, .icon_name = "content-save"};
        }
        snprintf(learn->template_label, sizeof(learn->template_label), "Template: %s",
                 learn->template != NULL ? learn->template->label : "Custom");
        ids[n] = TEMPLATE;
        learn->choices[n++] = (bruce_dialog_choice_t){.label = learn->template_label, .icon_name = "pencil"};
        const char *next = learn->template != NULL ? learn->template->names[learn->template_next] : NULL;
        if (next != NULL) {
            snprintf(learn->skip_label, sizeof(learn->skip_label), "Skip %s", next);
            ids[n] = SKIP;
            learn->choices[n++] = (bruce_dialog_choice_t){.label = learn->skip_label, .icon_name = "arrow-down"};
        }
        size_t first = n;
        for (size_t i = 0; i < learn->count; ++i) {
            ir_learn__button_t *button = &learn->buttons[i];
            learn->choices[n++] = (bruce_dialog_choice_t){
                .label = button->name,
                .icon_name = button->icon,
                .right_text = button->repeats > 0 ? button->times : NULL,
            };
        }
        if (learn->last < learn->count) selected = first + learn->last;
        learn->last = IR_LEARN__MAX;
        if (selected >= n) selected = n - 1;

        if (next != NULL) snprintf(learn->message, sizeof(learn->message), "Press %s on the remote", next);
        else if (learn->count == 0) snprintf(learn->message, sizeof(learn->message), "Point a remote here and press a button");
        else snprintf(learn->message, sizeof(learn->message), "Press more buttons, or pick one");

        bool heard = false;
        bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = ir_learn__poll,
            .poll_context = learn,
            .poll_interval_ms = IR_LEARN__POLL_MS,
            .out_poll_complete = &heard,
            .keep_input = keep_input,
        };
        bruce_result_t result = dialog__choice_ex(IR_LEARN__TITLE, learn->message, learn->choices, n, &selected, &options);
        keep_input = heard;
        if (heard) continue;
        if (result == BRUCE_ERR_CANCELLED) {
            (void)ir_learn__listen(learn, false);
            if (ir_learn__may_leave(learn)) return BRUCE_OK;
            continue;
        }
        if (result != BRUCE_OK) return result;

        /* Not listening meanwhile: a test would hear itself, and a press
         * would land while another screen is up. */
        (void)ir_learn__listen(learn, false);
        if (selected >= first) {
            ir_learn__button(learn, selected - first);
            continue;
        }
        switch (ids[selected]) {
        case SAVE: ir_learn__save(learn); break;
        case TEMPLATE: ir_learn__pick_template(learn); break;
        case SKIP:
            if (++learn->template_next == learn->template->count) learn->template = NULL;
            break;
        default: break;
        }
    }
}

bruce_result_t ir_learn__run(bool pick_template) {
    ir_learn__t *learn = memory__calloc(1, sizeof(*learn));
    if (learn == NULL) return BRUCE_ERR_NO_MEMORY;
    learn->heard = memory__malloc(IR_LEARN__RECORD_SIZE);
    learn->last = IR_LEARN__MAX;
    bruce_result_t result = BRUCE_ERR_NO_MEMORY;
    if (learn->heard != NULL) {
        if (pick_template) ir_learn__pick_template(learn);
        result = ir_learn__loop(learn);
    }
    (void)ir_learn__listen(learn, false);
    for (size_t i = 0; i < learn->count; ++i) memory__free(learn->buttons[i].record);
    memory__free(learn->heard);
    memory__free(learn);
    return result;
}
