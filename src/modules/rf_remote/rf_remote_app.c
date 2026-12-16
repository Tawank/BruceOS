#include "rf_remote_app.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/dialog.h"
#include "core_sdk/icon.h"
#include "core_sdk/memory.h"
#include "core_sdk/notification.h"
#include "core_sdk/result.h"
#include "core_sdk/rf.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/storage.h"
#include "rf_remote_file.h"

#define RF_REMOTE_APP__TITLE "RF Remote"
#define RF_REMOTE_APP__DIR "/BruceRF"
#define RF_REMOTE_APP__ICON "radio-handheld" /* A button's, until one is picked. */
#define RF_REMOTE_APP__KEY_REPEAT 10         /* RCSwitch sends a code this many times. */
#define RF_REMOTE_APP__RAW_REPEAT 3          /* As the scanner replays a capture. */
#define RF_REMOTE_APP__KEY_PULSES 130        /* 64 bits and the sync. */

/* ---- Sending ---- */

static bool rf_remote_app__tunes(const bruce_rf_module_t *info, uint32_t khz) {
    for (uint8_t i = 0; i < info->band_count; ++i) {
        if (khz >= info->bands[i].min_khz && khz <= info->bands[i].max_khz) return true;
    }
    return false;
}

/* The first module that tunes `khz` and no other app uses, else the first
 * that tunes it (opening it then says it's busy). */
static const char *rf_remote_app__module(uint32_t khz, size_t *out_index) {
    size_t count = rf__count(), busy = count;
    for (size_t i = 0; i < count; ++i) {
        bruce_rf_module_t info;
        if (rf__info(i, &info) != BRUCE_OK || !rf_remote_app__tunes(&info, khz)) continue;
        if (!info.in_use) {
            *out_index = i;
            return NULL;
        }
        if (busy == count) busy = i;
    }
    if (busy == count) return count == 0 ? "No RF module found" : "No RF module tunes this frequency";
    *out_index = busy;
    return NULL;
}

static bool rf_remote_app__is_ook(const char *preset) {
    return strstr(preset, "FSK") == NULL && strstr(preset, "MSK") == NULL;
}

/* Raw pulses in pieces rf__transmit() takes; a file's may be longer. */
static bruce_result_t rf_remote_app__send_raw(size_t module, const rf_remote_signal_t *signal) {
    int32_t *piece = memory__malloc(BRUCE_RF_BURST_PULSES_MAX * sizeof(*piece));
    if (piece == NULL) return BRUCE_ERR_NO_MEMORY;
    uint8_t repeat = signal->count <= BRUCE_RF_BURST_PULSES_MAX ? RF_REMOTE_APP__RAW_REPEAT : 1;
    bruce_result_t result = BRUCE_OK;
    for (size_t i = 0; i < signal->count && result == BRUCE_OK;) {
        size_t count = 0;
        while (i < signal->count && count < BRUCE_RF_BURST_PULSES_MAX) {
            int32_t us = signal->pulses[i++];
            if (us > (int32_t)BRUCE_RF_TRANSMIT_PULSE_MAX_US) us = (int32_t)BRUCE_RF_TRANSMIT_PULSE_MAX_US;
            if (us < -(int32_t)BRUCE_RF_TRANSMIT_PULSE_MAX_US) us = -(int32_t)BRUCE_RF_TRANSMIT_PULSE_MAX_US;
            if (us != 0) piece[count++] = us;
        }
        if (count == 0) continue;
        result = rf__transmit(module, signal->frequency_khz, piece, count, repeat);
        /* Too long to send three times. */
        if (result == BRUCE_ERR_INVALID_ARGUMENT && repeat > 1) {
            result = rf__transmit(module, signal->frequency_khz, piece, count, 1);
        }
    }
    memory__free(piece);
    return result;
}

static bruce_result_t rf_remote_app__transmit(size_t module, const rf_remote_signal_t *signal, size_t key_count,
                                              const int32_t *key_pulses) {
    if (key_count > 0) return rf__transmit(module, signal->frequency_khz, key_pulses, key_count, RF_REMOTE_APP__KEY_REPEAT);
    return rf_remote_app__send_raw(module, signal);
}

/* NULL once sent, else why not, in `reason` when it's not a fixed text. */
static const char *rf_remote_app__send(const rf_remote_signal_t *signal, char *reason, size_t reason_size) {
    if (!rf_remote_app__is_ook(signal->preset)) return "Bruce sends AM (OOK) signals only";
    int32_t key_pulses[RF_REMOTE_APP__KEY_PULSES];
    size_t key_count = 0;
    if (signal->has_key) {
        bruce_rf_code_t code = {.bits = signal->bits, .pulse_us = signal->te, .code = signal->key};
        snprintf(code.protocol, sizeof(code.protocol), "%s", signal->protocol);
        key_count = rf__encode(&code, key_pulses, RF_REMOTE_APP__KEY_PULSES);
    }
    if (key_count == 0 && signal->count == 0) {
        snprintf(reason, reason_size, "Bruce can't send %s signals yet", signal->protocol);
        return reason;
    }
    size_t module = 0;
    const char *missing = rf_remote_app__module(signal->frequency_khz, &module);
    if (missing != NULL) return missing;
    bruce_result_t result = rf__open(module);
    if (result == BRUCE_OK) {
        result = rf_remote_app__transmit(module, signal, key_count, key_pulses);
        (void)rf__close(module);
    }
    if (result == BRUCE_OK) return NULL;
    if (result == BRUCE_ERR_BUSY) return "The RF module is in use by another app";
    if (result == BRUCE_ERR_UNSUPPORTED) return "This RF module can't transmit";
    if (result == BRUCE_ERR_INVALID_ARGUMENT) return "This signal can't be sent as it is";
    snprintf(reason, reason_size, "Sending failed: %s", result__to_string(result));
    return reason;
}

/* ---- The screen ---- */

typedef struct {
    rf_remote_t remote;
    char path[BRUCE_STORAGE_PATH_MAX];
    char name[RF_REMOTE_NAME_MAX];
    bool unlocked;
    size_t selected;
} rf_remote_app__gui_t;

static void rf_remote_app__error(const char *text) { (void)dialog__message(BRUCE_DIALOG_ERROR, RF_REMOTE_APP__TITLE, text); }

static void rf_remote_app__send_shown(const rf_remote_signal_t *signal) {
    char reason[96];
    const char *error = rf_remote_app__send(signal, reason, sizeof(reason));
    if (error != NULL) {
        rf_remote_app__error(error);
        return;
    }
    (void)notification__post(
        &(bruce_notification_t){.icon = "radio-handheld", .title = "Sent", .text = signal->name, .duration_ms = 1000}
    );
}

static const char *rf_remote_app__icon(const rf_remote_signal_t *signal) {
    return signal->icon[0] != '\0' ? signal->icon : RF_REMOTE_APP__ICON;
}

static bool rf_remote_app__save(rf_remote_app__gui_t *gui) {
    bruce_result_t result = rf_remote__save(&gui->remote, gui->path);
    if (result == BRUCE_OK) return true;
    char text[96];
    snprintf(text, sizeof(text), "Saving failed: %s", result__to_string(result));
    rf_remote_app__error(text);
    return false;
}

/* Asks for a button's name; false when cancelled. */
static bool rf_remote_app__ask_name(const char *title, char *name, size_t size) {
    char typed[RF_REMOTE_NAME_MAX];
    if (dialog__text_input(title, "Name", name, false, typed, sizeof(typed)) != BRUCE_OK || typed[0] == '\0') {
        return false;
    }
    snprintf(name, size, "%s", typed);
    return true;
}

static void rf_remote_app__delete(rf_remote_app__gui_t *gui, size_t index) {
    const bruce_dialog_choice_t choices[] = {
        {.label = "Delete", .icon_name = "delete"},
        {.label = "Cancel"},
    };
    char message[RF_REMOTE_NAME_MAX + 16];
    snprintf(message, sizeof(message), "Delete %s?", gui->remote.signals[index].name);
    size_t selected = 1;
    if (dialog__choice_ex(RF_REMOTE_APP__TITLE, message, choices, 2, &selected, BRUCE_DIALOG_WINDOW) != BRUCE_OK ||
        selected != 0) {
        return;
    }
    rf_remote__remove(&gui->remote, index);
    if (gui->selected >= gui->remote.count && gui->selected > 0) gui->selected--;
}

/* Reorders the buttons, starting with `index` picked up; it stays selected. */
static void rf_remote_app__reorder(rf_remote_app__gui_t *gui, size_t index) {
    rf_remote_t *remote = &gui->remote;
    bruce_dialog_choice_t *choices = memory__calloc(remote->count, sizeof(*choices));
    size_t *order = memory__calloc(remote->count, sizeof(*order));
    if (choices != NULL && order != NULL) {
        for (size_t i = 0; i < remote->count; ++i) {
            choices[i] = (bruce_dialog_choice_t){
                .label = remote->signals[i].name, .icon_name = rf_remote_app__icon(&remote->signals[i])
            };
            order[i] = i;
        }
        if (dialog__reorder("Reorder - Save is at the top", choices, remote->count, order, index, BRUCE_DIALOG_WINDOW) ==
                BRUCE_OK &&
            rf_remote__reorder(remote, order) == BRUCE_OK) {
            for (size_t i = 0; i < remote->count; ++i) {
                if (order[i] == index) gui->selected = i;
            }
        }
    }
    memory__free(choices);
    memory__free(order);
}

/* A button's menu: unlocked, or a long press. */
static void rf_remote_app__edit(rf_remote_app__gui_t *gui, size_t index) {
    enum { SEND, RENAME, ICON, REORDER, DELETE, BACK, ENTRIES };
    rf_remote_signal_t *signal = &gui->remote.signals[index];
    const bruce_dialog_choice_t all[ENTRIES] = {
        [SEND] = {.label = "Send", .icon_name = "send"},
        [RENAME] = {.label = "Rename", .icon_name = "pencil"},
        [ICON] = {.label = "Change icon", .icon_name = rf_remote_app__icon(signal)},
        [REORDER] = {.label = "Reorder", .icon_name = "arrow-up-down"},
        [DELETE] = {.label = "Delete", .icon_name = "delete"},
        [BACK] = {.label = "Back"},
    };
    const bool shown[ENTRIES] = {
        [SEND] = true, [RENAME] = true, [ICON] = true, [REORDER] = gui->remote.count > 1,
        [DELETE] = true, [BACK] = true,
    };
    bruce_dialog_choice_t choices[ENTRIES];
    int ids[ENTRIES];
    size_t count = 0;
    for (int i = 0; i < ENTRIES; ++i) {
        if (!shown[i]) continue;
        choices[count] = all[i];
        ids[count++] = i;
    }
    size_t selected = 0;
    if (dialog__choice_ex(signal->name, NULL, choices, count, &selected, BRUCE_DIALOG_WINDOW) != BRUCE_OK) return;
    switch (ids[selected]) {
    case SEND: rf_remote_app__send_shown(signal); break;
    case RENAME:
        if (rf_remote_app__ask_name("Rename", signal->name, sizeof(signal->name))) gui->remote.changed = true;
        break;
    case ICON: {
        char icon[RF_REMOTE_ICON_MAX];
        if (icon__pick("Icon", signal->icon, true, icon, sizeof(icon)) == BRUCE_OK) {
            snprintf(signal->icon, sizeof(signal->icon), "%s", icon);
            gui->remote.changed = true;
        }
        break;
    }
    case REORDER: rf_remote_app__reorder(gui, index); break;
    case DELETE: rf_remote_app__delete(gui, index); break;
    default: break;
    }
}

static void rf_remote_app__add_from_file(rf_remote_app__gui_t *gui) {
    char path[BRUCE_STORAGE_PATH_MAX];
    if (dialog__pick_file(RF_REMOTE_APP__DIR, ".sub", path, sizeof(path), RF_REMOTE_APP__TITLE) != BRUCE_OK) return;
    size_t before = gui->remote.count;
    bruce_result_t result = rf_remote__add_file(&gui->remote, path);
    if (gui->remote.count > before) gui->selected = before;
    if (result == BRUCE_ERR_INVALID_ARGUMENT) rf_remote_app__error("No signal in that file");
    else if (result != BRUCE_OK) rf_remote_app__error("Could not read that file");
}

/* The last button's menu. True to leave. */
static bool rf_remote_app__options(rf_remote_app__gui_t *gui) {
    enum { LOCK, VIEW, ADD, SAVE, EXIT, BACK };
    rf_remote_t *remote = &gui->remote;
    const bruce_dialog_choice_t choices[] = {
        [LOCK] = {.label = gui->unlocked ? "Lock" : "Unlock to edit",
                  .icon_name = gui->unlocked ? "lock" : "lock-open-variant"},
        [VIEW] = {.label = remote->grid ? "Show as list" : "Show as grid",
                  .icon_name = remote->grid ? "view-list" : "view-grid"},
        [ADD] = {.label = "Add from file", .icon_name = "plus"},
        [SAVE] = {.label = "Save", .icon_name = "content-save", .right_text = remote->changed ? "unsaved" : NULL},
        [EXIT] = {.label = "Exit", .icon_name = "close"},
        [BACK] = {.label = "Back"},
    };
    size_t selected = BACK;
    if (dialog__choice_ex("Options", NULL, choices, sizeof(choices) / sizeof(choices[0]), &selected,
                          BRUCE_DIALOG_WINDOW) != BRUCE_OK) {
        return false;
    }
    switch (selected) {
    case LOCK: gui->unlocked = !gui->unlocked; break;
    case VIEW:
        remote->grid = !remote->grid;
        remote->changed = true;
        break;
    case ADD: rf_remote_app__add_from_file(gui); break;
    case SAVE:
        if (rf_remote_app__save(gui)) (void)dialog__message(BRUCE_DIALOG_SUCCESS, RF_REMOTE_APP__TITLE, "Saved");
        break;
    case EXIT: return true;
    default: break;
    }
    return false;
}

/* Asks to save what changed. True to leave. */
static bool rf_remote_app__may_leave(rf_remote_app__gui_t *gui) {
    if (!gui->remote.changed) return true;
    const bruce_dialog_choice_t choices[] = {
        {.label = "Save", .icon_name = "content-save"},
        {.label = "Don't save", .icon_name = "delete"},
        {.label = "Cancel"},
    };
    char message[RF_REMOTE_NAME_MAX + 24];
    snprintf(message, sizeof(message), "Save changes to %s?", gui->name);
    size_t selected = 0;
    if (dialog__choice_ex(RF_REMOTE_APP__TITLE, message, choices, 3, &selected, BRUCE_DIALOG_WINDOW) != BRUCE_OK) {
        return false;
    }
    return selected == 1 || (selected == 0 && rf_remote_app__save(gui));
}

/* The buttons, then Options. Locked a press sends; unlocked it edits. */
static bruce_result_t rf_remote_app__loop(rf_remote_app__gui_t *gui) {
    for (;;) {
        rf_remote_t *remote = &gui->remote;
        size_t count = remote->count;
        bruce_dialog_choice_t *choices = memory__calloc(count + 1, sizeof(*choices));
        if (choices == NULL) return BRUCE_ERR_NO_MEMORY;
        for (size_t i = 0; i < count; ++i) {
            choices[i] = (bruce_dialog_choice_t){
                .label = remote->signals[i].name, .icon_name = rf_remote_app__icon(&remote->signals[i])
            };
        }
        choices[count] = (bruce_dialog_choice_t){.label = "Options", .icon_name = "cog"};
        char title[RF_REMOTE_NAME_MAX + 12];
        snprintf(title, sizeof(title), gui->unlocked ? "%s (editing)" : "%s", gui->name);
        bool long_press = false;
        bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .layout = remote->grid ? BRUCE_DIALOG_LAYOUT_GRID : BRUCE_DIALOG_LAYOUT_LIST,
            .long_press = true,
            .out_long_press = &long_press,
        };
        if (gui->selected > count) gui->selected = count;
        bruce_result_t result = dialog__choice_ex(title, NULL, choices, count + 1, &gui->selected, &options);
        memory__free(choices);
        if (result == BRUCE_ERR_CANCELLED) {
            if (rf_remote_app__may_leave(gui)) return BRUCE_OK;
            continue;
        }
        if (result != BRUCE_OK) return result;
        if (gui->selected == count) {
            if (rf_remote_app__options(gui) && rf_remote_app__may_leave(gui)) return BRUCE_OK;
        } else if (gui->unlocked || long_press) {
            rf_remote_app__edit(gui, gui->selected);
        } else {
            rf_remote_app__send_shown(&remote->signals[gui->selected]);
        }
    }
}

static const char *rf_remote_app__load_error(bruce_result_t result) {
    if (result == BRUCE_ERR_INVALID_ARGUMENT) return "No signal in this file";
    if (result == BRUCE_ERR_NOT_FOUND) return "File not found";
    if (result == BRUCE_ERR_RESOURCE_LIMIT) return "The file is too big";
    return "Could not read the file";
}

static bruce_result_t rf_remote_app__gui(const char *path, size_t selected) {
    rf_remote_app__gui_t *gui = memory__calloc(1, sizeof(*gui));
    if (gui == NULL) return BRUCE_ERR_NO_MEMORY;
    snprintf(gui->path, sizeof(gui->path), "%s", path);
    rf_remote__title(path, gui->name, sizeof(gui->name));
    gui->selected = selected;
    bruce_result_t result = rf_remote__load(&gui->remote, gui->path);
    if (result == BRUCE_OK) result = rf_remote_app__loop(gui);
    else rf_remote_app__error(rf_remote_app__load_error(result));
    rf_remote__free(&gui->remote);
    memory__free(gui);
    return result;
}

static bruce_result_t rf_remote_app__pick_and_open(void) {
    char path[BRUCE_STORAGE_PATH_MAX];
    (void)storage__mkdir(RF_REMOTE_APP__DIR);
    bruce_result_t result = dialog__pick_file(RF_REMOTE_APP__DIR, ".sub", path, sizeof(path), RF_REMOTE_APP__TITLE);
    if (result != BRUCE_OK) return result == BRUCE_ERR_CANCELLED ? BRUCE_OK : result;
    return rf_remote_app__gui(path, 0);
}

/* ---- A signal the scanner just saved ---- */

/* A remote's file for the name typed: no '/' in it. */
static bool rf_remote_app__new_path(char *path, size_t size) {
    char name[RF_REMOTE_NAME_MAX] = "";
    for (;;) {
        char typed[RF_REMOTE_NAME_MAX];
        if (dialog__text_input("New remote", "Remote name", name, false, typed, sizeof(typed)) != BRUCE_OK ||
            typed[0] == '\0') {
            return false;
        }
        snprintf(name, sizeof(name), "%s", typed);
        for (char *at = name; *at != '\0'; ++at) {
            if (*at == '/' || *at == '\\') *at = '_';
        }
        snprintf(path, size, "%s/%s.sub", RF_REMOTE_APP__DIR, name);
        bool exists = false;
        if (storage__exists(path, &exists) == BRUCE_OK && !exists) return true;
        rf_remote_app__error("A remote with that name already exists");
    }
}

/* Moves the signals in `signal_path` into `remote_path`, a new remote when
 * it doesn't exist, each button named after what it sends; `out_index`
 * gets where the first went. */
static bruce_result_t rf_remote_app__move_in(const char *signal_path, const char *remote_path, size_t *out_index) {
    rf_remote_t *remote = memory__calloc(1, sizeof(*remote));
    if (remote == NULL) return BRUCE_ERR_NO_MEMORY;
    bool exists = false;
    bruce_result_t result = storage__exists(remote_path, &exists);
    if (result == BRUCE_OK && exists) result = rf_remote__load(remote, remote_path);
    size_t before = remote->count;
    if (result == BRUCE_OK) result = rf_remote__add_file(remote, signal_path);
    if (result == BRUCE_OK) {
        /* The scanner's files carry no names: not the file's, as one alone would get. */
        for (size_t i = before; i < remote->count; ++i) rf_remote__name_by_code(&remote->signals[i], i + 1);
        result = rf_remote__save(remote, remote_path);
    }
    if (result == BRUCE_OK) (void)storage__remove(signal_path);
    *out_index = before;
    rf_remote__free(remote);
    memory__free(remote);
    return result;
}

/* "rf_remote import <file>", from the scanner's Save: its signals go to a
 * new remote or one there is, or stay in their own file. Cancel deletes the
 * file and exits with BRUCE_ERR_CANCELLED, so the scanner keeps them. */
static bruce_result_t rf_remote_app__import(const char *signal_path) {
    enum { ADD, NEW, QUICK, CANCEL };
    char file_name[RF_REMOTE_NAME_MAX], quick[RF_REMOTE_NAME_MAX + 16];
    rf_remote__title(signal_path, file_name, sizeof(file_name));
    snprintf(quick, sizeof(quick), "Quick save as %s", file_name);
    const bruce_dialog_choice_t choices[] = {
        [ADD] = {.label = "Add to remote", .icon_name = "plus"},
        [NEW] = {.label = "New remote", .icon_name = "radio-handheld"},
        [QUICK] = {.label = quick, .icon_name = "content-save"},
        [CANCEL] = {.label = "Cancel"},
    };
    for (;;) {
        size_t selected = ADD;
        bruce_result_t result = dialog__choice_ex(RF_REMOTE_APP__TITLE, NULL, choices, sizeof(choices) / sizeof(choices[0]),
                                                  &selected, BRUCE_DIALOG_WINDOW);
        if (result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && selected == CANCEL)) {
            (void)storage__remove(signal_path);
            return BRUCE_ERR_CANCELLED;
        }
        if (result != BRUCE_OK) return result;
        if (selected == QUICK) {
            (void)notification__post(&(bruce_notification_t){
                .icon = "content-save", .title = "Saved", .text = file_name, .duration_ms = 1500
            });
            return BRUCE_OK;
        }
        char remote_path[BRUCE_STORAGE_PATH_MAX];
        if (selected == ADD) {
            if (dialog__pick_file(RF_REMOTE_APP__DIR, ".sub", remote_path, sizeof(remote_path), "Add to") != BRUCE_OK ||
                strcmp(remote_path, signal_path) == 0) {
                continue;
            }
        } else if (!rf_remote_app__new_path(remote_path, sizeof(remote_path))) {
            continue;
        }
        size_t index = 0;
        result = rf_remote_app__move_in(signal_path, remote_path, &index);
        if (result != BRUCE_OK) {
            char text[96];
            snprintf(text, sizeof(text), "Could not add it: %s", result__to_string(result));
            rf_remote_app__error(text);
            continue;
        }
        return rf_remote_app__gui(remote_path, index);
    }
}

/* ---- The terminal ---- */

static void rf_remote_app__usage(void) {
    stdio__printf("Usage: rf_remote [file.sub [send <button> | add <other.sub>]]\n"
                  "A .sub file's signals as a remote's buttons.\n"
                  "  rf_remote                  pick a file (on screen)\n"
                  "  rf_remote <file>           its buttons: on screen to press, else listed\n"
                  "  rf_remote <file> send <b>  send button <b>, by name or number\n"
                  "  rf_remote <file> add <f>   add file <f>'s signals to it\n");
}

static void rf_remote_app__list(const rf_remote_t *remote) {
    for (size_t i = 0; i < remote->count; ++i) {
        const rf_remote_signal_t *signal = &remote->signals[i];
        stdio__printf("%2u. %-20s %lu.%03lu MHz  %s\n", (unsigned)(i + 1), signal->name,
                      (unsigned long)(signal->frequency_khz / 1000u), (unsigned long)(signal->frequency_khz % 1000u),
                      signal->protocol);
    }
}

/* On screen (a launcher's "rf_remote <file> send <button>") a send is told
 * as a notification. */
static bruce_result_t rf_remote_app__command(const char *path, const char *command, const char *argument, bool gui) {
    rf_remote_t *remote = memory__calloc(1, sizeof(*remote));
    if (remote == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = rf_remote__load(remote, path);
    if (result != BRUCE_OK) {
        if (gui) rf_remote_app__error(rf_remote_app__load_error(result));
        else stdio__printf("rf_remote: %s\n", rf_remote_app__load_error(result));
    } else if (command == NULL) {
        rf_remote_app__list(remote);
    } else if (strcmp(command, "send") == 0) {
        const rf_remote_signal_t *signal = rf_remote__find(remote, argument);
        char reason[96];
        if (signal != NULL && gui) {
            rf_remote_app__send_shown(signal);
        } else {
            const char *error = signal != NULL ? rf_remote_app__send(signal, reason, sizeof(reason)) : "No such button";
            if (error != NULL) result = BRUCE_ERR_NOT_FOUND;
            if (error != NULL && gui) rf_remote_app__error(error);
            else if (error != NULL) stdio__printf("rf_remote: %s\n", error);
            else stdio__printf("Sent %s\n", signal->name);
        }
    } else {
        result = rf_remote__add_file(remote, argument);
        if (result == BRUCE_OK) result = rf_remote__save(remote, path);
        if (result == BRUCE_OK) stdio__printf("%u buttons\n", (unsigned)remote->count);
        else stdio__printf("rf_remote: adding failed (%s)\n", result__to_string(result));
    }
    rf_remote__free(remote);
    memory__free(remote);
    return result;
}

int rf_remote_app_main(int argc, char **argv) {
    const char *first = argc > 1 ? argv[1] : NULL;
    if (first != NULL && (strcmp(first, "--help") == 0 || strcmp(first, "-h") == 0)) {
        rf_remote_app__usage();
        return BRUCE_OK;
    }
    bool gui = runtime__is_gui_requested();
    if (first != NULL && strcmp(first, "import") == 0 && argc == 3 && gui) return rf_remote_app__import(argv[2]);
    bool command = argc == 4 && (strcmp(argv[2], "send") == 0 || strcmp(argv[2], "add") == 0);
    if ((argc > 2 && !command) || (first == NULL && !gui)) {
        rf_remote_app__usage();
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (command || !gui) return rf_remote_app__command(first, command ? argv[2] : NULL, command ? argv[3] : NULL, gui);
    return first == NULL ? rf_remote_app__pick_and_open() : rf_remote_app__gui(first, 0);
}
