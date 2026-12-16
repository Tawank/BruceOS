#include "remote_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "core_sdk/clipboard.h"
#include "core_sdk/config.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/icon.h"
#include "core_sdk/input.h"
#include "core_sdk/ir.h"
#include "core_sdk/memory.h"
#include "core_sdk/notification.h"
#include "core_sdk/result.h"
#include "core_sdk/rf.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/storage.h"
#include "remote_file.h"
#include "remote_listen.h"

#define REMOTE_APP__TITLE "Remote"
#define REMOTE_APP__RF_DIR "/BruceRF" /* Where the scanner saves, and new remotes go. */
#define REMOTE_APP__IR_DIR "/BruceIR" /* Where the IR app saves. */
#define REMOTE_APP__EXTENSIONS ".sub,.ir"
/* A button's, until one is picked. */
#define REMOTE_APP__RF_ICON "radio-handheld"
#define REMOTE_APP__IR_ICON "remote-tv"
#define REMOTE_APP__KEY_REPEAT 10         /* RCSwitch sends a code this many times. */
#define REMOTE_APP__RAW_REPEAT 3          /* As the scanner replays a capture. */
#define REMOTE_APP__KEY_PULSES 130        /* 64 bits and the sync. */

/* ---- Sending ---- */

static bool remote_app__tunes(const bruce_rf_module_t *info, uint32_t khz) {
    for (uint8_t i = 0; i < info->band_count; ++i) {
        if (khz >= info->bands[i].min_khz && khz <= info->bands[i].max_khz) return true;
    }
    return false;
}

/* The first module that tunes `khz` and no other app uses, else the first
 * that tunes it (opening it then says it's busy). */
static const char *remote_app__module(uint32_t khz, size_t *out_index) {
    size_t count = rf__count(), busy = count;
    for (size_t i = 0; i < count; ++i) {
        bruce_rf_module_t info;
        if (rf__info(i, &info) != BRUCE_OK || !remote_app__tunes(&info, khz)) continue;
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

static bool remote_app__is_ook(const char *preset) {
    return strstr(preset, "FSK") == NULL && strstr(preset, "MSK") == NULL;
}

/* Raw pulses in pieces rf__transmit() takes; a file's may be longer. */
static bruce_result_t remote_app__send_raw(size_t module, const remote_button_t *signal) {
    int32_t *piece = memory__malloc(BRUCE_RF_BURST_PULSES_MAX * sizeof(*piece));
    if (piece == NULL) return BRUCE_ERR_NO_MEMORY;
    uint8_t repeat = signal->count <= BRUCE_RF_BURST_PULSES_MAX ? REMOTE_APP__RAW_REPEAT : 1;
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

static bruce_result_t remote_app__transmit(size_t module, const remote_button_t *signal, size_t key_count,
                                              const int32_t *key_pulses) {
    if (key_count > 0) return rf__transmit(module, signal->frequency_khz, key_pulses, key_count, REMOTE_APP__KEY_REPEAT);
    return remote_app__send_raw(module, signal);
}

/* NULL once sent, else why not, in `reason` when it's not a fixed text. */
static const char *remote_app__send_rf(const remote_button_t *signal, char *reason, size_t reason_size) {
    if (!remote_app__is_ook(signal->preset)) return "Bruce sends AM (OOK) signals only";
    int32_t key_pulses[REMOTE_APP__KEY_PULSES];
    size_t key_count = 0;
    if (signal->has_key) {
        bruce_rf_code_t code = {.bits = signal->bits, .pulse_us = signal->te, .code = signal->key};
        snprintf(code.protocol, sizeof(code.protocol), "%s", signal->protocol);
        key_count = rf__encode(&code, key_pulses, REMOTE_APP__KEY_PULSES);
    }
    if (key_count == 0 && signal->count == 0) {
        snprintf(reason, reason_size, "Bruce can't send %s signals yet", signal->protocol);
        return reason;
    }
    size_t module = 0;
    const char *missing = remote_app__module(signal->frequency_khz, &module);
    if (missing != NULL) return missing;
    bruce_result_t result = rf__open(module);
    if (result == BRUCE_OK) {
        result = remote_app__transmit(module, signal, key_count, key_pulses);
        (void)rf__close(module);
    }
    if (result == BRUCE_OK) return NULL;
    if (result == BRUCE_ERR_BUSY) return "The RF module is in use by another app";
    if (result == BRUCE_ERR_UNSUPPORTED) return "This RF module can't transmit";
    if (result == BRUCE_ERR_INVALID_ARGUMENT) return "This signal can't be sent as it is";
    snprintf(reason, reason_size, "Sending failed: %s", result__to_string(result));
    return reason;
}

/* Its record as an .ir file holds it, sent once as the IR app sends a file. */
static const char *remote_app__send_ir(const remote_button_t *signal, char *reason, size_t reason_size) {
    if (ir__tx_pin() < 0) return "No IR transmitter on this device";
    bruce_result_t result = ir__transmit_record(signal->extra, 0);
    if (result == BRUCE_OK) return NULL;
    if (result == BRUCE_ERR_UNSUPPORTED) {
        snprintf(reason, reason_size, "Bruce can't send %s signals yet", signal->protocol[0] != '\0' ? signal->protocol : "these");
        return reason;
    }
    if (result == BRUCE_ERR_NOT_FOUND || result == BRUCE_ERR_INVALID_ARGUMENT) return "This signal can't be sent as it is";
    snprintf(reason, reason_size, "Sending failed: %s", result__to_string(result));
    return reason;
}

static const char *remote_app__send(remote_kind_t kind, const remote_button_t *signal, char *reason, size_t reason_size) {
    return kind == REMOTE_KIND_IR ? remote_app__send_ir(signal, reason, reason_size)
                                  : remote_app__send_rf(signal, reason, reason_size);
}

static const char *remote_app__default_icon(remote_kind_t kind) {
    return kind == REMOTE_KIND_IR ? REMOTE_APP__IR_ICON : REMOTE_APP__RF_ICON;
}

/* ---- The screen ---- */

typedef struct {
    remote_t remote;
    char path[BRUCE_STORAGE_PATH_MAX];
    char name[REMOTE_NAME_MAX];
    bool unlocked;
    size_t selected;
} remote_app__gui_t;

static void remote_app__error(const char *text) { (void)dialog__message(BRUCE_DIALOG_ERROR, REMOTE_APP__TITLE, text); }

static void remote_app__send_shown(remote_kind_t kind, const remote_button_t *signal) {
    char reason[96];
    const char *error = remote_app__send(kind, signal, reason, sizeof(reason));
    if (error != NULL) {
        remote_app__error(error);
        return;
    }
    (void)notification__post(&(bruce_notification_t){
        .icon = remote_app__default_icon(kind), .title = "Sent", .text = signal->name, .duration_ms = 1000
    });
}

static const char *remote_app__icon(remote_kind_t kind, const remote_button_t *signal) {
    return signal->icon[0] != '\0' ? signal->icon : remote_app__default_icon(kind);
}

static bool remote_app__save(remote_app__gui_t *gui) {
    bruce_result_t result = remote__save(&gui->remote, gui->path);
    if (result == BRUCE_OK) return true;
    char text[96];
    snprintf(text, sizeof(text), "Saving failed: %s", result__to_string(result));
    remote_app__error(text);
    return false;
}

/* Asks for a button's name; false when cancelled. */
static bool remote_app__ask_name(const char *title, char *name, size_t size) {
    char typed[REMOTE_NAME_MAX];
    if (dialog__text_input(title, "Name", name, false, typed, sizeof(typed)) != BRUCE_OK || typed[0] == '\0') {
        return false;
    }
    snprintf(name, size, "%s", typed);
    return true;
}

static void remote_app__delete(remote_app__gui_t *gui, size_t index) {
    const bruce_dialog_choice_t choices[] = {
        {.label = "Delete", .icon_name = "delete"},
        {.label = "Cancel"},
    };
    char message[REMOTE_NAME_MAX + 16];
    snprintf(message, sizeof(message), "Delete %s?", gui->remote.signals[index].name);
    size_t selected = 1;
    if (dialog__choice_ex(REMOTE_APP__TITLE, message, choices, 2, &selected, BRUCE_DIALOG_WINDOW) != BRUCE_OK ||
        selected != 0) {
        return;
    }
    remote__remove(&gui->remote, index);
    if (gui->selected >= gui->remote.count && gui->selected > 0) gui->selected--;
}

/* Reorders the buttons, starting with `index` picked up; it stays selected. */
static void remote_app__reorder(remote_app__gui_t *gui, size_t index) {
    remote_t *remote = &gui->remote;
    bruce_dialog_choice_t *choices = memory__calloc(remote->count, sizeof(*choices));
    size_t *order = memory__calloc(remote->count, sizeof(*order));
    if (choices != NULL && order != NULL) {
        for (size_t i = 0; i < remote->count; ++i) {
            choices[i] = (bruce_dialog_choice_t){
                .label = remote->signals[i].name, .icon_name = remote_app__icon(remote->kind, &remote->signals[i])
            };
            order[i] = i;
        }
        if (dialog__reorder("Reorder - Save is at the top", choices, remote->count, order, index, BRUCE_DIALOG_WINDOW) ==
                BRUCE_OK &&
            remote__reorder(remote, order) == BRUCE_OK) {
            for (size_t i = 0; i < remote->count; ++i) {
                if (order[i] == index) gui->selected = i;
            }
        }
    }
    memory__free(choices);
    memory__free(order);
}

/* A button's menu: unlocked, or a long press. */
/* `text`, in double quotes when it has a space. */
static const char *remote_app__quoted(const char *text, char *out, size_t size) {
    if (strchr(text, ' ') == NULL) return text;
    snprintf(out, size, "\"%s\"", text);
    return out;
}

static void remote_app__copy(const char *command, const char *what) {
    if (clipboard__set_text(command) != BRUCE_OK) {
        remote_app__error("Copying failed");
        return;
    }
    (void)notification__post(&(bruce_notification_t){
        .icon = "content-copy", .title = "Copied", .text = what, .duration_ms = 2000
    });
}

#define REMOTE_APP__SHELL_LINE_MAX 512 /* The shell's longest line. */

/* An IR record's `key:` field, trimmed, into `out`; false when absent. */
static bool remote_app__ir_field(const char *record, const char *key, char *out, size_t size) {
    size_t key_length = strlen(key);
    for (const char *line = record; line != NULL && *line != '\0';) {
        const char *end = strchr(line, '\n');
        size_t length = end != NULL ? (size_t)(end - line) : strlen(line);
        if (length > key_length && strncasecmp(line, key, key_length) == 0 && line[key_length] == ':') {
            const char *value = line + key_length + 1;
            while (*value == ' ' || *value == '\t') value++;
            size_t value_length = (size_t)(line + length - value);
            while (value_length > 0 && (value[value_length - 1] == ' ' || value[value_length - 1] == '\r')) value_length--;
            if (value_length == 0 || value_length >= size) return false;
            memcpy(out, value, value_length);
            out[value_length] = '\0';
            return true;
        }
        line = end != NULL ? end + 1 : NULL;
    }
    return false;
}

/* Hex without its spaces, e.g. "07 00 00 00" as "07000000". */
static void remote_app__squeeze(char *text) {
    char *to = text;
    for (const char *from = text; *from != '\0'; ++from) {
        if (*from != ' ') *to++ = *from;
    }
    *to = '\0';
}

/* The `ir tx` / `ir tx_raw` that sends an IR button; false when it can't
 * be one, for a protocol `ir tx` doesn't send or a raw one too long. */
static bool remote_app__ir_tx_command(const char *record, char *out, size_t size) {
    static const char *const tx_protocols[] = {"NEC", "NECext", "Samsung32", "SIRC", "SIRC15", "SIRC20", "SONY"};
    char type[16], protocol[24], value[40], bits[8], address[24], command[24];
    if (record == NULL || !remote_app__ir_field(record, "type", type, sizeof(type))) return false;
    if (strcasecmp(type, "raw") == 0) {
        char frequency[12];
        const char *data = strstr(record, "data:");
        if (data == NULL) return false;
        data += 5;
        while (*data == ' ') data++;
        size_t data_length = strcspn(data, "\r\n");
        if (!remote_app__ir_field(record, "frequency", frequency, sizeof(frequency))) snprintf(frequency, sizeof(frequency), "38000");
        int length = snprintf(out, size, "ir tx_raw %s %.*s", frequency, (int)data_length, data);
        return length > 0 && (size_t)length < size && (size_t)length <= REMOTE_APP__SHELL_LINE_MAX;
    }
    if (strcasecmp(type, "parsed") != 0 || !remote_app__ir_field(record, "protocol", protocol, sizeof(protocol))) {
        return false;
    }
    bool known = false;
    for (size_t i = 0; i < sizeof(tx_protocols) / sizeof(tx_protocols[0]); ++i) known |= strcasecmp(protocol, tx_protocols[i]) == 0;
    if (!known) return false;
    int length = -1;
    if (remote_app__ir_field(record, "value", value, sizeof(value))) {
        remote_app__squeeze(value);
        if (!remote_app__ir_field(record, "bits", bits, sizeof(bits))) snprintf(bits, sizeof(bits), "32");
        length = snprintf(out, size, "ir tx %s %s %s", protocol, value, bits);
    } else if (remote_app__ir_field(record, "address", address, sizeof(address)) &&
               remote_app__ir_field(record, "command", command, sizeof(command))) {
        remote_app__squeeze(address);
        remote_app__squeeze(command);
        /* `ir tx` reads two 8-digit hex arguments as address and command. */
        if (strlen(address) != 8 || strlen(command) != 8) return false;
        length = snprintf(out, size, "ir tx %s %s %s", protocol, address, command);
    }
    return length > 0 && (size_t)length < size;
}

/* The first byte pairs of hex like "07000000", least significant first. */
static uint32_t remote_app__hex_le(const char *hex) {
    uint32_t value = 0;
    unsigned int byte = 0;
    for (unsigned int i = 0; i < 4 && sscanf(hex + i * 2u, "%2x", &byte) == 1; ++i) value |= (uint32_t)byte << (i * 8u);
    return value;
}

/* The value `ir rx` prints for an IR button, when the receiver decodes it:
 * NEC and NECext, as a value or as an address and command. */
static bool remote_app__ir_heard_value(const char *record, char *out, size_t size) {
    char type[16], protocol[24], value[40], address[24], command[24];
    if (record == NULL || !remote_app__ir_field(record, "type", type, sizeof(type)) || strcasecmp(type, "parsed") != 0 ||
        !remote_app__ir_field(record, "protocol", protocol, sizeof(protocol))) {
        return false;
    }
    bool nec = strcasecmp(protocol, "NEC") == 0, necext = strcasecmp(protocol, "NECext") == 0;
    if (!nec && !necext) return false;
    uint32_t frame = 0;
    if (remote_app__ir_field(record, "value", value, sizeof(value))) {
        remote_app__squeeze(value);
        char *end = NULL;
        unsigned long parsed = strtoul(value, &end, 16);
        if (end == value || *end != '\0') return false;
        frame = (uint32_t)parsed;
    } else if (remote_app__ir_field(record, "address", address, sizeof(address)) &&
               remote_app__ir_field(record, "command", command, sizeof(command))) {
        /* As ir__transmit_parsed() builds the frame. */
        remote_app__squeeze(address);
        remote_app__squeeze(command);
        uint32_t a = remote_app__hex_le(address);
        uint8_t c = (uint8_t)remote_app__hex_le(command);
        uint32_t high = nec ? ((a & 0xffu) << 8) | (uint8_t)~(uint8_t)a : a & 0xffffu;
        frame = (high << 16) | ((uint32_t)c << 8) | (uint8_t)~c;
    } else {
        return false;
    }
    snprintf(out, size, "%08lX", (unsigned long)frame);
    return true;
}

#define REMOTE_APP__LISTEN_MAX 320

/* How the terminal tells this button's signal: `receive` puts the line
 * naming it into $sig, and `test` is the `if` condition. False where the
 * receiver can't tell (raw, or IR it doesn't decode): `receive` is then the
 * plain command that listens. */
static bool remote_app__match(const remote_app__gui_t *gui, const remote_button_t *signal, char *receive,
                              size_t receive_size, char *test, size_t test_size) {
    if (gui->remote.kind == REMOTE_KIND_IR) {
        char value[12];
        if (!remote_app__ir_heard_value(signal->extra, value, sizeof(value))) {
            snprintf(receive, receive_size, "ir rx%s",
                     signal->extra != NULL && strstr(signal->extra, "type: raw") ? " raw" : "");
            return false;
        }
        snprintf(receive, receive_size, "sig=$(ir rx | grep \"value:\")");
        snprintf(test, test_size, "[ \"$sig\" = \"value: %s\" ]", value);
        return true;
    }
    char mhz[16];
    snprintf(mhz, sizeof(mhz), "%lu.%02lu", (unsigned long)(signal->frequency_khz / 1000u),
             (unsigned long)(signal->frequency_khz % 1000u / 10u));
    if (!signal->has_key) {
        snprintf(receive, receive_size, "rf raw %s", mhz);
        return false;
    }
    /* As the decoder prints it: "24 bit 4455CC TE 330"; the TE varies. */
    char hex[20];
    uint32_t high = (uint32_t)(signal->key >> 32), low = (uint32_t)signal->key;
    if (high != 0) snprintf(hex, sizeof(hex), "%lX%08lX", (unsigned long)high, (unsigned long)low);
    else snprintf(hex, sizeof(hex), "%lX", (unsigned long)low);
    snprintf(receive, receive_size, "sig=$(rf raw %s | grep \" %u bit %s TE\")", mhz, (unsigned)signal->bits, hex);
    snprintf(test, test_size, "[ -n \"$sig\" ]");
    return true;
}

typedef enum {
    REMOTE_APP__LISTEN_LOOP, /* Says the button's name each time it's heard. */
    REMOTE_APP__LISTEN_ECHO, /* Once: its name, else "No match". */
    REMOTE_APP__LISTEN_EMIT, /* Once: presses `key` (shell's emit) when it's this button. */
} remote_app__listen_t;

/* The lines for the terminal; false when it can't tell this button (then
 * `out` is the plain listen command). */
static bool remote_app__listen_command(const remote_app__gui_t *gui, const remote_button_t *signal,
                                       remote_app__listen_t kind, const char *key, char *out, size_t size) {
    char receive[96], test[64];
    if (!remote_app__match(gui, signal, receive, sizeof(receive), test, sizeof(test))) {
        snprintf(out, size, "%s", receive);
        return false;
    }
    if (kind == REMOTE_APP__LISTEN_LOOP) {
        snprintf(out, size,
                 "while true; do\n"
                 "  %s\n"
                 "  if %s; then\n"
                 "    echo \"%s\"\n"
                 "  fi\n"
                 "done",
                 receive, test, signal->name);
    } else if (kind == REMOTE_APP__LISTEN_ECHO) {
        snprintf(out, size,
                 "%s\n"
                 "if %s; then\n"
                 "  echo \"%s\"\n"
                 "else\n"
                 "  echo \"No match\"\n"
                 "fi",
                 receive, test, signal->name);
    } else {
        snprintf(out, size,
                 "%s\n"
                 "if %s; then\n"
                 "  emit %s\n"
                 "fi",
                 receive, test, key);
    }
    return true;
}

/* A key for `emit`, picked from the usual ones; the button's own name's
 * key first when it's one. NULL when cancelled. */
static const char *remote_app__pick_key(const remote_button_t *signal) {
    static const char *const keys[] = {"UP", "DOWN", "LEFT", "RIGHT", "SELECT", "BACK", "MENU", "HOME", "PREV", "NEXT"};
    enum { COUNT = sizeof(keys) / sizeof(keys[0]) };
    bruce_dialog_choice_t choices[COUNT];
    size_t selected = 0;
    int32_t code = 0;
    const char *own = input__code_by_name(signal->name, &code) ? input__name_of_code(code) : NULL;
    for (size_t i = 0; i < COUNT; ++i) {
        choices[i] = (bruce_dialog_choice_t){.label = keys[i]};
        if (own != NULL && strcmp(own, keys[i]) == 0) selected = i;
    }
    if (dialog__choice_ex("Key to press", "When the signal is this button", choices, COUNT, &selected,
                          BRUCE_DIALOG_WINDOW) != BRUCE_OK) {
        return NULL;
    }
    return keys[selected];
}

/* The button's signal on one line, e.g. "NEC 07F802FD" or
 * "433.92 MHz Princeton 24 bit 4455CC". */
static void remote_app__describe(const remote_app__gui_t *gui, const remote_button_t *signal, char *out, size_t size) {
    if (gui->remote.kind == REMOTE_KIND_IR) {
        char protocol[24], value[12], address[24], command[24], raw[16];
        const char *record = signal->extra;
        if (record != NULL && remote_app__ir_field(record, "type", raw, sizeof(raw)) && strcasecmp(raw, "raw") == 0) {
            snprintf(out, size, "Raw IR signal");
        } else if (record == NULL || !remote_app__ir_field(record, "protocol", protocol, sizeof(protocol))) {
            snprintf(out, size, "IR signal");
        } else if (remote_app__ir_heard_value(record, value, sizeof(value))) {
            snprintf(out, size, "%s %s", protocol, value);
        } else if (remote_app__ir_field(record, "address", address, sizeof(address)) &&
                   remote_app__ir_field(record, "command", command, sizeof(command))) {
            remote_app__squeeze(address);
            remote_app__squeeze(command);
            snprintf(out, size, "%s %s %s", protocol, address, command);
        } else {
            snprintf(out, size, "%s", protocol);
        }
        return;
    }
    char mhz[16];
    snprintf(mhz, sizeof(mhz), "%lu.%02lu MHz", (unsigned long)(signal->frequency_khz / 1000u),
             (unsigned long)(signal->frequency_khz % 1000u / 10u));
    if (!signal->has_key) {
        snprintf(out, size, "%s %s", mhz, signal->protocol[0] != '\0' ? signal->protocol : "RAW");
        return;
    }
    char hex[20];
    uint32_t high = (uint32_t)(signal->key >> 32), low = (uint32_t)signal->key;
    if (high != 0) snprintf(hex, sizeof(hex), "%lX%08lX", (unsigned long)high, (unsigned long)low);
    else snprintf(hex, sizeof(hex), "%lX", (unsigned long)low);
    snprintf(out, size, "%s %s %u bit %s", mhz, signal->protocol, (unsigned)signal->bits, hex);
}

/* Commands for the terminal: one to hear this button's signal, as it was
 * captured, and one to send it. */
static void remote_app__terminal_commands(const remote_app__gui_t *gui, const remote_button_t *signal) {
    enum { SEND, LOOP, ECHO, EMIT, BACK };
    /* On the heap: the app's stack is small, and the dialog runs deep. */
    char *listen = memory__malloc(REMOTE_APP__LISTEN_MAX + REMOTE_APP__SHELL_LINE_MAX + 1);
    if (listen == NULL) return;
    char *send = listen + REMOTE_APP__LISTEN_MAX;
    /* `ir tx` when it can be, else the remote's own. */
    if (gui->remote.kind != REMOTE_KIND_IR ||
        !remote_app__ir_tx_command(signal->extra, send, REMOTE_APP__SHELL_LINE_MAX + 1)) {
        char path[BRUCE_STORAGE_PATH_MAX + 2], name[REMOTE_NAME_MAX + 2];
        snprintf(send, REMOTE_APP__SHELL_LINE_MAX + 1, "remote %s send %s",
                 remote_app__quoted(gui->path, path, sizeof(path)), remote_app__quoted(signal->name, name, sizeof(name)));
    }
    /* Without a way to tell it, only the plain listen. */
    bool matches = remote_app__listen_command(gui, signal, REMOTE_APP__LISTEN_ECHO, NULL, listen, REMOTE_APP__LISTEN_MAX);
    char message[96]; /* One line: a choice's message doesn't take more. */
    remote_app__describe(gui, signal, message, sizeof(message));
    bruce_dialog_choice_t choices[BACK + 1];
    int ids[BACK + 1];
    size_t count = 0;
    choices[count] = (bruce_dialog_choice_t){.label = "Copy send command", .icon_name = "content-copy"};
    ids[count++] = SEND;
    if (matches) {
        choices[count] = (bruce_dialog_choice_t){.label = "Copy listen loop", .icon_name = "replay"};
        ids[count++] = LOOP;
        choices[count] = (bruce_dialog_choice_t){.label = "Copy listen if (echo)", .icon_name = "console"};
        ids[count++] = ECHO;
        choices[count] = (bruce_dialog_choice_t){.label = "Copy listen if (emit)", .icon_name = "keyboard"};
        ids[count++] = EMIT;
    } else {
        choices[count] = (bruce_dialog_choice_t){.label = "Copy listen command", .icon_name = "console"};
        ids[count++] = ECHO;
    }
    choices[count] = (bruce_dialog_choice_t){.label = "Back"};
    ids[count++] = BACK;
    size_t selected = 0;
    if (dialog__choice_ex("Terminal commands", message, choices, count, &selected, BRUCE_DIALOG_WINDOW) == BRUCE_OK) {
        switch (ids[selected]) {
        case SEND: remote_app__copy(send, "Send command"); break;
        case LOOP:
            (void)remote_app__listen_command(gui, signal, REMOTE_APP__LISTEN_LOOP, NULL, listen, REMOTE_APP__LISTEN_MAX);
            remote_app__copy(listen, "Listen loop");
            break;
        case ECHO: remote_app__copy(listen, matches ? "Listen if (echo)" : "Listen command"); break;
        case EMIT: {
            const char *key = remote_app__pick_key(signal);
            if (key == NULL) break;
            (void)remote_app__listen_command(gui, signal, REMOTE_APP__LISTEN_EMIT, key, listen, REMOTE_APP__LISTEN_MAX);
            remote_app__copy(listen, "Listen if (emit)");
            break;
        }
        default: break;
        }
    }
    memory__free(listen);
}

static void remote_app__edit(remote_app__gui_t *gui, size_t index) {
    enum { SEND, RENAME, ICON, REORDER, DELETE, TERMINAL, BACK, ENTRIES };
    remote_button_t *signal = &gui->remote.signals[index];
    const bruce_dialog_choice_t all[ENTRIES] = {
        [SEND] = {.label = "Send", .icon_name = "send"},
        [RENAME] = {.label = "Rename", .icon_name = "pencil"},
        [ICON] = {.label = "Change icon", .icon_name = remote_app__icon(gui->remote.kind, signal)},
        [REORDER] = {.label = "Reorder", .icon_name = "arrow-up-down"},
        [DELETE] = {.label = "Delete", .icon_name = "delete"},
        [TERMINAL] = {.label = "Terminal commands", .icon_name = "console"},
        [BACK] = {.label = "Back"},
    };
    const bool shown[ENTRIES] = {
        [SEND] = true, [RENAME] = true, [ICON] = true, [REORDER] = gui->remote.count > 1,
        [DELETE] = true, [TERMINAL] = true, [BACK] = true,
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
    case SEND: remote_app__send_shown(gui->remote.kind, signal); break;
    case RENAME:
        if (remote_app__ask_name("Rename", signal->name, sizeof(signal->name))) gui->remote.changed = true;
        break;
    case ICON: {
        char icon[REMOTE_ICON_MAX];
        if (icon__pick("Icon", signal->icon, true, icon, sizeof(icon)) == BRUCE_OK) {
            snprintf(signal->icon, sizeof(signal->icon), "%s", icon);
            gui->remote.changed = true;
        }
        break;
    }
    case REORDER: remote_app__reorder(gui, index); break;
    case DELETE: remote_app__delete(gui, index); break;
    case TERMINAL: remote_app__terminal_commands(gui, signal); break;
    default: break;
    }
}

/* Only files of the remote's own kind: its buttons are all sent one way. */
static void remote_app__add_from_file(remote_app__gui_t *gui) {
    char path[BRUCE_STORAGE_PATH_MAX];
    bool ir = gui->remote.kind == REMOTE_KIND_IR;
    if (dialog__pick_file(ir ? REMOTE_APP__IR_DIR : REMOTE_APP__RF_DIR, ir ? ".ir" : ".sub", path, sizeof(path),
                          REMOTE_APP__TITLE) != BRUCE_OK) {
        return;
    }
    size_t before = gui->remote.count;
    bruce_result_t result = remote__add_file(&gui->remote, path);
    if (gui->remote.count > before) gui->selected = before;
    if (result == BRUCE_ERR_INVALID_ARGUMENT) remote_app__error("No signal in that file");
    else if (result != BRUCE_OK) remote_app__error("Could not read that file");
}

/* The last button's menu. True to leave. */
/* ---- Starting as a remote for BruceOS itself ---- */

#define REMOTE_APP__LISTEN_COMMAND "BG=1 remote listen "

/* Whether startup already runs `remote listen` on `path`. */
static bool remote_app__in_startup(const char *path) {
    const bruce_config_startup_apps_t *apps = config__get_startup_apps();
    for (size_t i = 0; apps != NULL && i < apps->count; ++i) {
        const char *listen = strstr(apps->items[i], "remote listen ");
        if (listen == NULL) continue;
        const char *file = listen + strlen("remote listen ");
        size_t length = strlen(path);
        if (*file == '"') file++;
        if (strncmp(file, path, length) == 0 && (file[length] == '\0' || file[length] == '"')) return true;
    }
    return false;
}

/* Adds "BG=1 remote listen <path>" to the startup apps, once: from the
 * next boot this remote's UP, DOWN, ... buttons drive BruceOS. */
static void remote_app__add_to_startup(remote_app__gui_t *gui) {
    if (remote_listen__key_buttons(&gui->remote) == 0) {
        remote_app__error("No button is named UP, DOWN, LEFT, RIGHT, OK, BACK or EXIT: rename them first");
        return;
    }
    /* It listens for what the file holds. */
    if (gui->remote.changed && !remote_app__save(gui)) return;
    if (remote_app__in_startup(gui->path)) {
        (void)dialog__message(BRUCE_DIALOG_INFO, REMOTE_APP__TITLE, "It's already in the startup apps");
        return;
    }
    char command[BRUCE_CONFIG_STARTUP_APP_MAX_LEN + 2];
    int length = strchr(gui->path, ' ') != NULL
                     ? snprintf(command, sizeof(command), REMOTE_APP__LISTEN_COMMAND "\"%s\"", gui->path)
                     : snprintf(command, sizeof(command), REMOTE_APP__LISTEN_COMMAND "%s", gui->path);
    if (length < 0 || (size_t)length > BRUCE_CONFIG_STARTUP_APP_MAX_LEN) {
        remote_app__error("Its path is too long for a startup app");
        return;
    }
    bruce_result_t result = config__add_startup_app(command);
    if (result == BRUCE_OK) {
        (void)dialog__message(BRUCE_DIALOG_SUCCESS, REMOTE_APP__TITLE,
                              "Added: from the next start this remote controls BruceOS");
    } else if (result == BRUCE_ERR_RESOURCE_LIMIT) {
        remote_app__error("The startup apps are full: remove one in Config first");
    } else {
        char text[64];
        snprintf(text, sizeof(text), "Adding failed: %s", result__to_string(result));
        remote_app__error(text);
    }
}

static bool remote_app__options(remote_app__gui_t *gui) {
    enum { LOCK, VIEW, ADD, STARTUP, SAVE, EXIT, BACK };
    remote_t *remote = &gui->remote;
    const bruce_dialog_choice_t choices[] = {
        [LOCK] = {.label = gui->unlocked ? "Lock" : "Unlock to edit",
                  .icon_name = gui->unlocked ? "lock" : "lock-open-variant"},
        [VIEW] = {.label = remote->grid ? "Show as list" : "Show as grid",
                  .icon_name = remote->grid ? "view-list" : "view-grid"},
        [ADD] = {.label = "Add from file", .icon_name = "plus"},
        [STARTUP] = {.label = "Add to startup as a BruceOS remote", .icon_name = "remote-tv"},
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
    case ADD: remote_app__add_from_file(gui); break;
    case STARTUP: remote_app__add_to_startup(gui); break;
    case SAVE:
        if (remote_app__save(gui)) (void)dialog__message(BRUCE_DIALOG_SUCCESS, REMOTE_APP__TITLE, "Saved");
        break;
    case EXIT: return true;
    default: break;
    }
    return false;
}

/* Asks to save what changed. True to leave. */
static bool remote_app__may_leave(remote_app__gui_t *gui) {
    if (!gui->remote.changed) return true;
    const bruce_dialog_choice_t choices[] = {
        {.label = "Save", .icon_name = "content-save"},
        {.label = "Don't save", .icon_name = "delete"},
        {.label = "Cancel"},
    };
    char message[REMOTE_NAME_MAX + 24];
    snprintf(message, sizeof(message), "Save changes to %s?", gui->name);
    size_t selected = 0;
    if (dialog__choice_ex(REMOTE_APP__TITLE, message, choices, 3, &selected, BRUCE_DIALOG_WINDOW) != BRUCE_OK) {
        return false;
    }
    return selected == 1 || (selected == 0 && remote_app__save(gui));
}

/* The buttons, then Options. Locked a press sends; unlocked it edits. */
static bruce_result_t remote_app__loop(remote_app__gui_t *gui) {
    for (;;) {
        remote_t *remote = &gui->remote;
        size_t count = remote->count;
        bruce_dialog_choice_t *choices = memory__calloc(count + 1, sizeof(*choices));
        if (choices == NULL) return BRUCE_ERR_NO_MEMORY;
        for (size_t i = 0; i < count; ++i) {
            choices[i] = (bruce_dialog_choice_t){
                .label = remote->signals[i].name, .icon_name = remote_app__icon(remote->kind, &remote->signals[i])
            };
        }
        choices[count] = (bruce_dialog_choice_t){.label = "Options", .icon_name = "cog"};
        char title[REMOTE_NAME_MAX + 12];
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
            /* Switched away, not Back: show it again once it's in front. */
            if (display__await_redraw()) continue;
            if (remote_app__may_leave(gui)) return BRUCE_OK;
            continue;
        }
        if (result != BRUCE_OK) return result;
        if (gui->selected == count) {
            if (remote_app__options(gui) && remote_app__may_leave(gui)) return BRUCE_OK;
        } else if (gui->unlocked || long_press) {
            remote_app__edit(gui, gui->selected);
        } else {
            remote_app__send_shown(remote->kind, &remote->signals[gui->selected]);
        }
    }
}

static const char *remote_app__load_error(bruce_result_t result) {
    if (result == BRUCE_ERR_INVALID_ARGUMENT) return "No signal in this file";
    if (result == BRUCE_ERR_NOT_FOUND) return "File not found";
    if (result == BRUCE_ERR_RESOURCE_LIMIT) return "The file is too big";
    return "Could not read the file";
}

static bruce_result_t remote_app__gui(const char *path, size_t selected) {
    remote_app__gui_t *gui = memory__calloc(1, sizeof(*gui));
    if (gui == NULL) return BRUCE_ERR_NO_MEMORY;
    snprintf(gui->path, sizeof(gui->path), "%s", path);
    remote__title(path, gui->name, sizeof(gui->name));
    gui->selected = selected;
    bruce_result_t result = remote__load(&gui->remote, gui->path);
    if (result == BRUCE_OK) result = remote_app__loop(gui);
    else remote_app__error(remote_app__load_error(result));
    remote__free(&gui->remote);
    memory__free(gui);
    return result;
}

/* `only`: "ir" or "rf" to pick from that kind's folder, else NULL for both
 * from the top: Sub-GHz remotes are in /BruceRF, infrared ones in /BruceIR. */
static bruce_result_t remote_app__pick_and_open(const char *only) {
    char path[BRUCE_STORAGE_PATH_MAX];
    const char *folder = "/", *extensions = REMOTE_APP__EXTENSIONS;
    if (only != NULL && strcmp(only, "ir") == 0) {
        folder = REMOTE_APP__IR_DIR;
        extensions = ".ir";
    } else if (only != NULL) {
        folder = REMOTE_APP__RF_DIR;
        extensions = ".sub";
    }
    if (only != NULL) (void)storage__mkdir(folder);
    bruce_result_t result = dialog__pick_file(folder, extensions, path, sizeof(path), REMOTE_APP__TITLE);
    if (result != BRUCE_OK) return result == BRUCE_ERR_CANCELLED ? BRUCE_OK : result;
    return remote_app__gui(path, 0);
}

/* ---- Signals the RF scanner or the IR app just saved ---- */

/* A remote's file for the name typed, of `kind`: no '/' in it. */
static bool remote_app__new_path(remote_kind_t kind, char *path, size_t size) {
    char name[REMOTE_NAME_MAX] = "";
    for (;;) {
        char typed[REMOTE_NAME_MAX];
        if (dialog__text_input("New remote", "Remote name", name, false, typed, sizeof(typed)) != BRUCE_OK ||
            typed[0] == '\0') {
            return false;
        }
        snprintf(name, sizeof(name), "%s", typed);
        for (char *at = name; *at != '\0'; ++at) {
            if (*at == '/' || *at == '\\') *at = '_';
        }
        if (kind == REMOTE_KIND_IR) snprintf(path, size, "%s/%s.ir", REMOTE_APP__IR_DIR, name);
        else snprintf(path, size, "%s/%s.sub", REMOTE_APP__RF_DIR, name);
        bool exists = false;
        if (storage__exists(path, &exists) == BRUCE_OK && !exists) return true;
        remote_app__error("A remote with that name already exists");
    }
}

/* Moves the signals in `signal_path` into `remote_path`, a new remote when
 * it doesn't exist; `out_index` gets where the first went. Sub-GHz buttons
 * are named after what they send; the IR app names its own. */
static bruce_result_t remote_app__move_in(const char *signal_path, const char *remote_path, size_t *out_index) {
    remote_t *remote = memory__calloc(1, sizeof(*remote));
    if (remote == NULL) return BRUCE_ERR_NO_MEMORY;
    bool exists = false;
    bruce_result_t result = storage__exists(remote_path, &exists);
    if (result == BRUCE_OK && exists) result = remote__load(remote, remote_path);
    if (result == BRUCE_OK && !exists) remote->kind = remote__kind_of(remote_path);
    size_t before = remote->count;
    if (result == BRUCE_OK) result = remote__add_file(remote, signal_path);
    if (result == BRUCE_OK) {
        /* The scanner's files carry no names: not the file's, as one alone would get. */
        for (size_t i = before; remote->kind == REMOTE_KIND_SUB && i < remote->count; ++i) {
            remote__name_by_code(&remote->signals[i], i + 1);
        }
        result = remote__save(remote, remote_path);
    }
    if (result == BRUCE_OK) (void)storage__remove(signal_path);
    *out_index = before;
    remote__free(remote);
    memory__free(remote);
    return result;
}

/* "remote import <file>", from the RF scanner's or the IR app's Save: its
 * signals go to a new remote or one there is of the same kind, or stay in
 * their own file. Cancel deletes the file and exits with
 * BRUCE_ERR_CANCELLED, so the app keeps them. */
static bruce_result_t remote_app__import(const char *signal_path) {
    enum { ADD, NEW, QUICK, CANCEL };
    remote_kind_t kind = remote__kind_of(signal_path);
    bool ir = kind == REMOTE_KIND_IR;
    char file_name[REMOTE_NAME_MAX], quick[REMOTE_NAME_MAX + 16];
    remote__title(signal_path, file_name, sizeof(file_name));
    snprintf(quick, sizeof(quick), "Quick save as %s", file_name);
    const bruce_dialog_choice_t choices[] = {
        [ADD] = {.label = "Add to remote", .icon_name = "plus"},
        [NEW] = {.label = "New remote", .icon_name = remote_app__default_icon(kind)},
        [QUICK] = {.label = quick, .icon_name = "content-save"},
        [CANCEL] = {.label = "Cancel"},
    };
    for (;;) {
        size_t selected = ADD;
        bruce_result_t result = dialog__choice_ex(REMOTE_APP__TITLE, NULL, choices, sizeof(choices) / sizeof(choices[0]),
                                                  &selected, BRUCE_DIALOG_WINDOW);
        /* Switched away isn't Cancel: that would delete what was just saved. */
        if (result == BRUCE_ERR_CANCELLED && display__await_redraw()) continue;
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
            if (dialog__pick_file(ir ? REMOTE_APP__IR_DIR : REMOTE_APP__RF_DIR, ir ? ".ir" : ".sub", remote_path,
                                  sizeof(remote_path), "Add to") != BRUCE_OK ||
                strcmp(remote_path, signal_path) == 0) {
                continue;
            }
        } else if (!remote_app__new_path(kind, remote_path, sizeof(remote_path))) {
            continue;
        }
        size_t index = 0;
        result = remote_app__move_in(signal_path, remote_path, &index);
        if (result != BRUCE_OK) {
            char text[96];
            snprintf(text, sizeof(text), "Could not add it: %s", result__to_string(result));
            remote_app__error(text);
            continue;
        }
        return remote_app__gui(remote_path, index);
    }
}

/* ---- The terminal ---- */

static void remote_app__usage(void) {
    stdio__printf("Usage: remote [ir | rf | listen <file> | file [send <button> | add <other>]]\n"
                  "A .sub (Sub-GHz) or .ir (infrared) file's signals as a remote's buttons.\n"
                  "  remote                  pick a file (on screen)\n"
                  "  remote ir | rf          pick an infrared or Sub-GHz one (on screen)\n"
                  "  remote <file>           its buttons: on screen to press, else listed\n"
                  "  remote <file> send <b>  send button <b>, by name or number\n"
                  "  remote <file> add <f>   add file <f>'s signals to it, of the same kind\n"
                  "  remote listen <file>    no screen: its buttons named UP, DOWN, LEFT, RIGHT,\n"
                  "                          OK, BACK or EXIT press those keys, until stopped;\n"
                  "                          run it in the background: BG=1 remote listen <file>\n");
}

static void remote_app__list(const remote_t *remote) {
    for (size_t i = 0; i < remote->count; ++i) {
        const remote_button_t *signal = &remote->signals[i];
        if (remote->kind == REMOTE_KIND_IR) {
            stdio__printf("%2u. %-20s IR  %s\n", (unsigned)(i + 1), signal->name, signal->protocol);
            continue;
        }
        stdio__printf("%2u. %-20s %lu.%03lu MHz  %s\n", (unsigned)(i + 1), signal->name,
                      (unsigned long)(signal->frequency_khz / 1000u), (unsigned long)(signal->frequency_khz % 1000u),
                      signal->protocol);
    }
}

/* On screen (a launcher's "remote <file> send <button>") a send is told
 * as a notification. */
static bruce_result_t remote_app__command(const char *path, const char *command, const char *argument, bool gui) {
    remote_t *remote = memory__calloc(1, sizeof(*remote));
    if (remote == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = remote__load(remote, path);
    if (result != BRUCE_OK) {
        if (gui) remote_app__error(remote_app__load_error(result));
        else stdio__printf("remote: %s\n", remote_app__load_error(result));
    } else if (command == NULL) {
        remote_app__list(remote);
    } else if (strcmp(command, "send") == 0) {
        const remote_button_t *signal = remote__find(remote, argument);
        char reason[96];
        if (signal != NULL && gui) {
            remote_app__send_shown(remote->kind, signal);
        } else {
            const char *error =
                signal != NULL ? remote_app__send(remote->kind, signal, reason, sizeof(reason)) : "No such button";
            if (error != NULL) result = BRUCE_ERR_NOT_FOUND;
            if (error != NULL && gui) remote_app__error(error);
            else if (error != NULL) stdio__printf("remote: %s\n", error);
            else stdio__printf("Sent %s\n", signal->name);
        }
    } else {
        result = remote__add_file(remote, argument);
        if (result == BRUCE_OK) result = remote__save(remote, path);
        if (result == BRUCE_OK) stdio__printf("%u buttons\n", (unsigned)remote->count);
        else if (result == BRUCE_ERR_UNSUPPORTED) stdio__printf("remote: can't add a .sub file's signals to an .ir remote, or the other way\n");
        else stdio__printf("remote: adding failed (%s)\n", result__to_string(result));
    }
    remote__free(remote);
    memory__free(remote);
    return result;
}

int remote_app_main(int argc, char **argv) {
    const char *first = argc > 1 ? argv[1] : NULL;
    if (first != NULL && (strcmp(first, "--help") == 0 || strcmp(first, "-h") == 0)) {
        remote_app__usage();
        return BRUCE_OK;
    }
    if (first != NULL && strcmp(first, "listen") == 0) {
        if (argc == 3) return remote_listen__run(argv[2]);
        remote_app__usage();
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    bool gui = runtime__is_gui_requested();
    if (first != NULL && strcmp(first, "import") == 0 && argc == 3 && gui) return remote_app__import(argv[2]);
    bool command = argc == 4 && (strcmp(argv[2], "send") == 0 || strcmp(argv[2], "add") == 0);
    bool kind_only = first != NULL && (strcmp(first, "ir") == 0 || strcmp(first, "rf") == 0);
    if ((argc > 2 && !command) || ((first == NULL || kind_only) && !gui)) {
        remote_app__usage();
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (command || !gui) return remote_app__command(first, command ? argv[2] : NULL, command ? argv[3] : NULL, gui);
    if (first == NULL || strcmp(first, "ir") == 0 || strcmp(first, "rf") == 0) return remote_app__pick_and_open(first);
    return remote_app__gui(first, 0);
}
