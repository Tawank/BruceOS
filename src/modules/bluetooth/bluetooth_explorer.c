#include "bluetooth_explorer.h"
#include "idasen.h"

#include <stdio.h>
#include <string.h>
#include "core_sdk/app_config.h"
#include "core_sdk/bluetooth.h"
#include "core_sdk/bluetooth_gatt.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/input.h"
#include "core_sdk/memory.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/storage.h"

#define LOG_ROWS 16
#define TEXT_SIZE 4096
#define WATCH_FLAGS (BRUCE_GATT_NOTIFY | BRUCE_GATT_INDICATE)

typedef bluetooth_gatt__value_t value_t;
typedef bluetooth_gatt__item_t item_t;
typedef struct {
    idasen_t desk;
    bool has_desk;
    int count;
    item_t items[BRUCE_GATT_MAX_ITEMS];
    bool watching[BRUCE_GATT_MAX_ITEMS], pinned[BRUCE_GATT_MAX_ITEMS];
    char peer[24], address[24];
    value_t value;
    char text[TEXT_SIZE];
    bruce_dialog_choice_t choices[BRUCE_GATT_MAX_ITEMS + 4];
    char labels[BRUCE_GATT_MAX_ITEMS][52], flags[BRUCE_GATT_MAX_ITEMS][6];
    int indices[BRUCE_GATT_MAX_ITEMS + 4];
} explorer_t;

typedef struct {
    const char *uuid, *name;
} uuid_name_t;

static const uuid_name_t names[] = {
    {"0x1800", "Generic Access"}, {"0x1801", "Generic Attribute"},
    {"0x180a", "Device Information"}, {"0x180d", "Heart Rate"},
    {"0x180f", "Battery"}, {"0x1812", "Human Interface Device"},
    {"0x181a", "Environmental Sensing"}, {"0x2a00", "Device Name"},
    {"0x2a01", "Appearance"}, {"0x2a05", "Service Changed"},
    {"0x2a19", "Battery Level"}, {"0x2a24", "Model Number"},
    {"0x2a25", "Serial Number"}, {"0x2a26", "Firmware Revision"},
    {"0x2a27", "Hardware Revision"}, {"0x2a28", "Software Revision"},
    {"0x2a29", "Manufacturer"}, {"0x2a37", "Heart Rate Measurement"},
    {"0x2a4a", "HID Information"}, {"0x2a4b", "Report Map"},
    {"0x2a4c", "HID Control Point"}, {"0x2a4d", "HID Report"},
    {"0x2a4e", "Protocol Mode"}, {"0x2a50", "PnP ID"},
    {"0x2a6e", "Temperature"}, {"0x2a6f", "Humidity"},
    {"99fa0001-338a-1024-8a49-009c0215f78a", "Desk Control"},
    {"99fa0002-338a-1024-8a49-009c0215f78a", "Desk Command"},
    {"99fa0020-338a-1024-8a49-009c0215f78a", "Desk Position"},
    {"99fa0021-338a-1024-8a49-009c0215f78a", "Height and Speed"},
    {"99fa0030-338a-1024-8a49-009c0215f78a", "Desk Reference"},
    {"99fa0031-338a-1024-8a49-009c0215f78a", "Target Position"},
};

static const char *explorer__name(const item_t *item) {
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i)
        if (!strcmp(item->uuid, names[i].uuid)) return names[i].name;
    return item->uuid;
}

static void explorer__flags(char *text, uint8_t props) {
    if (props & BRUCE_GATT_READ) *text++ = 'R';
    if (props & (BRUCE_GATT_WRITE | BRUCE_GATT_WRITE_NO_RESPONSE)) *text++ = 'W';
    if (props & BRUCE_GATT_NOTIFY) *text++ = 'N';
    if (props & BRUCE_GATT_INDICATE) *text++ = 'I';
    *text = 0;
}

static unsigned explorer__le16(const uint8_t *p) { return p[0] | ((unsigned)p[1] << 8); }

static void explorer__decode(const item_t *item, const value_t *v, char *out, size_t cap) {
    const uint8_t *p = v->data;
    const char *id = item->uuid;
    size_t n = v->length;
    out[0] = 0;
    if (!strcmp(id, "0x2a19") && n == 1 && p[0] <= 100) snprintf(out, cap, "%u%%", p[0]);
    else if (!strcmp(id, "0x2a6e") && n == 2)
        snprintf(out, cap, "%.2f C", (int16_t)explorer__le16(p) / 100.0);
    else if (!strcmp(id, "0x2a6f") && n == 2) snprintf(out, cap, "%.2f%% RH", explorer__le16(p) / 100.0);
    else if (!strcmp(id, "0x2a37") && n >= 2 && (!(p[0] & 1) || n >= 3))
        snprintf(out, cap, "%u bpm", p[0] & 1 ? explorer__le16(p + 1) : p[1]);
    else if (!strcmp(id, "99fa0021-338a-1024-8a49-009c0215f78a") && n == 4)
        snprintf(out, cap, "%.2f cm  %.1f mm/s", 62.0 + explorer__le16(p) / 100.0,
                 (int16_t)explorer__le16(p + 2) / 10.0);
}

static void explorer__format(explorer_t *e, const value_t *v, int format) {
    char decoded[64];
    explorer__decode(&e->items[v->index], v, decoded, sizeof(decoded));
    size_t used = snprintf(e->text, TEXT_SIZE, "%s\n%s%s%u bytes\n", e->items[v->index].uuid, decoded,
                           decoded[0] ? "\n" : "", v->length);
    for (size_t i = 0; i < v->length && used + 5 < TEXT_SIZE; ++i) {
        uint8_t c = v->data[i];
        if (format == 2) e->text[used++] = c >= 32 && c < 127 ? (char)c : '.';
        else used += snprintf(e->text + used, TEXT_SIZE - used, format ? "%u " : "%02X ", c);
    }
    e->text[used] = 0;
}

static bruce_result_t explorer__choose(const char *title, const char *message,
                                       const bruce_dialog_choice_t *rows, size_t count, size_t *selected) {
    bruce_result_t result;
    do {
        result = dialog__choice_ex(title, message, rows, count, selected, BRUCE_DIALOG_WINDOW);
    } while (result == BRUCE_ERR_CANCELLED && display__await_redraw());
    return result;
}

static void explorer__error(bruce_result_t result) {
    if (result != BRUCE_OK && result != BRUCE_ERR_CANCELLED)
        (void)dialog__message(BRUCE_DIALOG_ERROR, "BLE Explorer", result__to_string(result));
}

static void explorer__read(explorer_t *e, int index) {
    bruce_result_t result = bluetooth_gatt__read(index, &e->value);
    if (result != BRUCE_OK) {
        explorer__error(result);
        return;
    }
    const char *formats[] = {"Hex", "Decimal", "ASCII"};
    int format = 0;
    for (;;) {
        explorer__format(e, &e->value, format);
        bruce_viewer_id_t viewer;
        char title[48];
        snprintf(title, sizeof(title), "%s - Select: format", formats[format]);
        if (dialog__create_text_viewer(title, e->text, &viewer) != BRUCE_OK) return;
        bool next = false;
        bruce_input_event_t key;
        while (input__read(&key, UINT32_MAX) == BRUCE_OK) {
            if (key.action != BRUCE_INPUT_PRESS) continue;
            if (key.code == BRUCE_INPUT_CODE_BACK || key.code == BRUCE_INPUT_CODE_BUTTON_B) break;
            if (key.code == BRUCE_INPUT_CODE_SELECT || key.code == BRUCE_INPUT_CODE_BUTTON_A) {
                next = true;
                break;
            }
            if (key.code == BRUCE_INPUT_CODE_DOWN || key.code == BRUCE_INPUT_CODE_UP)
                (void)dialog__viewer_scroll(viewer, key.code == BRUCE_INPUT_CODE_DOWN ? 1 : -1);
        }
        (void)dialog__viewer_close(viewer);
        if (!next) return;
        format = (format + 1) % 3;
    }
}

typedef struct {
    value_t rows[LOG_ROWS], last[BRUCE_GATT_MAX_WATCHES];
    unsigned seen;
    unsigned count, next;
} history_t;

static void explorer__history(explorer_t *e, history_t *log, bool paused) {
    size_t used = snprintf(e->text, TEXT_SIZE, "%s  Select: options\n", paused ? "Paused" : "Live");
    if (!log->count) snprintf(e->text + used, TEXT_SIZE - used, "Waiting for changes...");
    for (unsigned i = 0; i < log->count; i++) {
        value_t *v = &log->rows[(log->next + LOG_ROWS - 1 - i) % LOG_ROWS];
        char decoded[64];
        explorer__decode(&e->items[v->index], v, decoded, sizeof(decoded));
        used += snprintf(e->text + used, TEXT_SIZE - used, "%lu.%03u #%u %s\n",
                         (unsigned long)(v->time_ms / 1000), (unsigned)(v->time_ms % 1000), v->index,
                         explorer__name(&e->items[v->index]));
        if (decoded[0]) used += snprintf(e->text + used, TEXT_SIZE - used, "%s\n", decoded);
        else {
            for (int j = 0; j < v->length && j < 12; ++j)
                used += snprintf(e->text + used, TEXT_SIZE - used, "%02X ", v->data[j]);
            used += snprintf(e->text + used, TEXT_SIZE - used, "%s\n", v->length > 12 ? "..." : "");
        }
    }
}

static bruce_result_t explorer__save(explorer_t *e, const history_t *log) {
    const char *path = "/BruceBLE/monitor.log";
    bruce_result_t result = storage__mkdir("/BruceBLE");
    if (result != BRUCE_OK && result != BRUCE_ERR_ALREADY_EXISTS) return result;
    bruce_file_id_t file;
    result = storage__open(path, BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE | BRUCE_STORAGE_OPEN_APPEND, &file);
    if (result != BRUCE_OK) return result;
    for (unsigned i = log->count; i && result == BRUCE_OK; --i) {
        const value_t *v = &log->rows[(log->next + LOG_ROWS - i) % LOG_ROWS];
        const item_t *item = &e->items[v->index];
        size_t used = snprintf(e->text, TEXT_SIZE, "%s %llu %s %s #%u ", e->peer,
                               (unsigned long long)v->time_ms, e->items[item->service].uuid, item->uuid, v->index);
        for (size_t j = 0; j < v->length; ++j)
            used += snprintf(e->text + used, TEXT_SIZE - used, "%02X", v->data[j]);
        e->text[used++] = '\n';
        size_t written = 0;
        result = storage__write(file, e->text, used, &written);
        if (result == BRUCE_OK && written != used) result = BRUCE_ERR_IO;
    }
    bruce_result_t closed = storage__close(file);
    if (result == BRUCE_OK) result = closed;
    if (result == BRUCE_OK) (void)dialog__message(BRUCE_DIALOG_INFO, "Saved", path);
    return result;
}

static bool explorer__changed(history_t *log, const value_t *value) {
    unsigned slot = 0;
    while (slot < log->seen && log->last[slot].index != value->index) ++slot;
    if (slot < log->seen) {
        const value_t *old = &log->last[slot];
        if (old->length == value->length && !memcmp(old->data, value->data, value->length)) return false;
    } else if (slot < BRUCE_GATT_MAX_WATCHES) ++log->seen;
    if (slot < BRUCE_GATT_MAX_WATCHES) log->last[slot] = *value;
    log->rows[log->next] = *value;
    log->next = (log->next + 1) % LOG_ROWS;
    if (log->count < LOG_ROWS) ++log->count;
    return true;
}

static void explorer__monitor(explorer_t *e) {
    history_t *log = memory__calloc(1, sizeof(*log));
    if (!log) { explorer__error(BRUCE_ERR_NO_MEMORY); return; }
    bool paused = false, exit = false;
    bruce_result_t result = BRUCE_OK;
    while (!exit) {
        bruce_viewer_id_t viewer;
        explorer__history(e, log, paused);
        result = dialog__create_text_viewer("BLE Monitor", e->text, &viewer);
        if (result != BRUCE_OK) break;
        bool options = false;
        while (!exit && !options) {
            bool redraw = false;
            for (int n = 0; n < 8; n++) {
                result = bluetooth_gatt__take(&e->value);
                if (result == BRUCE_ERR_TIMEOUT) { result = BRUCE_OK; break; }
                if (result != BRUCE_OK) { exit = true; break; }
                if (!paused && e->watching[e->value.index] && explorer__changed(log, &e->value)) redraw = true;
            }
            if (redraw) {
                explorer__history(e, log, paused);
                (void)dialog__viewer_set_text(viewer, e->text);
            }
            if (exit) break;
            bruce_input_event_t key;
            bruce_result_t read = input__read(&key, 100);
            if (read == BRUCE_ERR_TIMEOUT) continue;
            if (read != BRUCE_OK) { exit = true; break; }
            if (key.action != BRUCE_INPUT_PRESS) continue;
            if (key.code == BRUCE_INPUT_CODE_BACK || key.code == BRUCE_INPUT_CODE_BUTTON_B) exit = true;
            if (key.code == BRUCE_INPUT_CODE_SELECT || key.code == BRUCE_INPUT_CODE_BUTTON_A) options = true;
            if (key.code == BRUCE_INPUT_CODE_DOWN || key.code == BRUCE_INPUT_CODE_UP)
                (void)dialog__viewer_scroll(viewer, key.code == BRUCE_INPUT_CODE_DOWN ? 1 : -1);
        }
        (void)dialog__viewer_close(viewer);
        if (!options) break;
        const bruce_dialog_choice_t rows[] = {
            {.label = paused ? "Resume" : "Pause"}, {.label = "Save log"}, {.label = "Clear"}, {.label = "Done"},
        };
        size_t selected = 0;
        if (explorer__choose("Monitor", NULL, rows, 4, &selected) != BRUCE_OK) continue;
        if (selected == 0) paused = !paused;
        if (selected == 1) explorer__error(explorer__save(e, log));
        if (selected == 2) log->seen = log->count = log->next = 0;
        if (selected == 3) exit = true;
    }
    memory__free(log);
    explorer__error(result);
}

#define PIN_LIMIT 12
typedef struct {
    char keys[PIN_LIMIT][84];
    char *values[PIN_LIMIT];
} pins_t;

static bruce_result_t explorer__pins(explorer_t *e, bool save) {
    pins_t *pins = memory__calloc(1, sizeof(*pins));
    if (!pins) return BRUCE_ERR_NO_MEMORY;
    for (int i = 0; i < PIN_LIMIT; ++i) pins->values[i] = pins->keys[i];
    size_t n = save ? 0 : app_config__get_string_array("bluetooth", e->peer, pins->values,
                                                       sizeof(pins->keys[0]), PIN_LIMIT);
    bruce_result_t result = BRUCE_OK;
    for (int i = 0; i < e->count; i++) {
        const item_t *item = &e->items[i];
        if (item->restricted || !(item->properties & (BRUCE_GATT_READ | WATCH_FLAGS))) continue;
        char key[84];
        snprintf(key, sizeof(key), "%s|%s|%u", e->items[item->service].uuid, item->uuid, item->handle);
        if (!save) {
            for (size_t j = 0; j < n; ++j)
                if (!strcmp(key, pins->keys[j])) e->pinned[i] = true;
        } else if (e->pinned[i]) {
            if (n == PIN_LIMIT) { result = BRUCE_ERR_RESOURCE_LIMIT; break; }
            strcpy(pins->keys[n++], key);
        }
    }
    if (save && result == BRUCE_OK)
        result = app_config__set_string_array("bluetooth", e->peer, (const char *const *)pins->values, n);
    memory__free(pins);
    return result;
}

static void explorer__detail(explorer_t *e, int i) {
    const item_t *item = &e->items[i];
    size_t selected = 0;
    for (;;) {
        enum { READ, WATCH, MONITOR, PIN, INFO, BACK };
        bruce_dialog_choice_t rows[6];
        int actions[6];
        size_t n = 0;
        if (!item->restricted && (item->properties & BRUCE_GATT_READ)) {
            actions[n] = READ;
            rows[n++] = (bruce_dialog_choice_t){.label = "Read"};
        }
        if (!item->restricted && (item->properties & WATCH_FLAGS)) {
            actions[n] = WATCH;
            rows[n++] = (bruce_dialog_choice_t){.label = e->watching[i] ? "Stop watching" : "Watch"};
            if (e->watching[i]) {
                actions[n] = MONITOR;
                rows[n++] = (bruce_dialog_choice_t){.label = "View monitor"};
            }
        }
        if (n) {
            actions[n] = PIN;
            rows[n++] = (bruce_dialog_choice_t){.label = e->pinned[i] ? "Remove from Remote" : "Add to Remote"};
        }
        actions[n] = INFO;
        rows[n++] = (bruce_dialog_choice_t){.label = "Details"};
        actions[n] = BACK;
        rows[n++] = (bruce_dialog_choice_t){.label = "Back"};
        if (explorer__choose(explorer__name(item), item->restricted ? "Reserved for input" : e->flags[i],
                             rows, n, &selected) != BRUCE_OK) return;
        bruce_result_t result = BRUCE_OK;
        switch (actions[selected]) {
            case READ: explorer__read(e, i); break;
            case WATCH:
                result = bluetooth_gatt__watch(i, !e->watching[i]);
                if (result == BRUCE_OK) {
                    e->watching[i] = !e->watching[i];
                    if (e->watching[i]) ++selected;
                }
                break;
            case MONITOR: explorer__monitor(e); break;
            case PIN:
                e->pinned[i] = !e->pinned[i];
                result = explorer__pins(e, true);
                if (result != BRUCE_OK) e->pinned[i] = !e->pinned[i];
                break;
            case INFO:
                snprintf(e->text, TEXT_SIZE, "%s  #%d  0x%04X  %s", item->uuid, i, item->handle, e->flags[i]);
                (void)dialog__message(BRUCE_DIALOG_INFO, "Characteristic", e->text);
                break;
            default: return;
        }
        explorer__error(result);
    }
}

static bool desk__select(int32_t code) {
    return code == BRUCE_INPUT_CODE_SELECT || code == BRUCE_INPUT_CODE_BUTTON_A;
}

/* Move only during a sustained Select press: the one that chose the menu row
 * if it is still down, else a fresh one. A tap never moves the desk. Any
 * other input, including a queued release during a BLE read, ends the hold. */
static bruce_result_t desk__hold(explorer_t *e, int direction, int target) {
    char prompt[64];
    if (target) snprintf(prompt, sizeof(prompt), "Hold Select to %d.%02d cm", target / 100, target % 100);
    else snprintf(prompt, sizeof(prompt), "Hold Select to move %s", direction > 0 ? "up" : "down");
    bruce_result_t result = dialog__message_show(BRUCE_DIALOG_INFO, "IDASEN", prompt);
    if (result != BRUCE_OK) return result;
    /* The menu acts on press, so the choosing press's release is still due. */
    bruce_input_event_t key;
    result = input__read(&key, 250);
    if (result == BRUCE_OK) {
        if (key.action != BRUCE_INPUT_RELEASE || !desk__select(key.code)) return BRUCE_ERR_CANCELLED;
        do {
            result = input__read(&key, UINT32_MAX);
            if (result != BRUCE_OK) return result;
        } while (key.action != BRUCE_INPUT_PRESS);
        if (!desk__select(key.code)) return BRUCE_ERR_CANCELLED;
        if (input__read(&key, 250) != BRUCE_ERR_TIMEOUT) return BRUCE_ERR_CANCELLED;
    } else if (result != BRUCE_ERR_TIMEOUT) return result;
    result = BRUCE_OK;
    uint64_t start = runtime__now(), progress = start;
    int previous = -1;
    while (runtime__now() - start < 8000) {
        int height = idasen__height(&e->desk, &e->value);
        if (height < 0) { result = height; break; }
        if (!direction) direction = height < target ? 1 : -1;
        int limit = target ? target : direction > 0 ? 12700 : 6200;
        if ((limit - height) * direction <= (target ? 50 : 0)) break;
        if (previous < 0 || (height - previous) * direction > 0) {
            previous = height;
            progress = runtime__now();
        } else if (runtime__now() - progress > 900 || (height - previous) * direction < -10) {
            result = BRUCE_ERR_INVALID_STATE;
            break;
        }
        snprintf(prompt, sizeof(prompt), "%d.%02d cm  Release to stop", height / 100, height % 100);
        result = dialog__message_show(BRUCE_DIALOG_INFO, "IDASEN", prompt);
        if (result != BRUCE_OK || runtime__now() - start >= 8000 ||
            input__read(&key, 0) != BRUCE_ERR_TIMEOUT) break;
        result = idasen__move(&e->desk, &e->value, direction);
        if (result != BRUCE_OK || input__read(&key, 75) != BRUCE_ERR_TIMEOUT) break;
    }
    bruce_result_t stopped = idasen__move(&e->desk, NULL, 0);
    return stopped == BRUCE_OK ? result : stopped;
}

static void desk__menu(explorer_t *e) {
    char path[40], height[40], labels[2][40];
    char last[24];
    if (!app_config__get_string("bluetooth", "last_desk", "", last, sizeof(last)) || strcmp(last, e->address))
        explorer__error(app_config__set_string("bluetooth", "last_desk", e->address));
    snprintf(path, sizeof(path), "desks.%s", e->peer);
    int presets[2] = {0};
    app_config__get_int_array("bluetooth", path, presets, 2);
    size_t selected = 0;
    for (;;) {
        int current = idasen__height(&e->desk, &e->value);
        if (current < 0) { explorer__error(current); return; }
        snprintf(height, sizeof(height), "Height %d.%02d cm", current / 100, current % 100);
        for (int i = 0; i < 2; ++i) {
            const char *name = i ? "Standing" : "Sitting";
            if (presets[i] >= 6200 && presets[i] <= 12700)
                snprintf(labels[i], sizeof(labels[i]), "%s %d.%02d cm", name, presets[i] / 100, presets[i] % 100);
            else {
                presets[i] = 0;
                snprintf(labels[i], sizeof(labels[i]), "%s (unset)", name);
            }
        }
        const bruce_dialog_choice_t rows[] = {
            {.label = "Up"}, {.label = "Down"}, {.label = "Stop"},
            {.label = labels[0]}, {.label = labels[1]}, {.label = "Save sitting height"},
            {.label = "Save standing height"}, {.label = "Refresh height"}, {.label = "Back"},
        };
        if (explorer__choose("IKEA IDASEN", height, rows, 9, &selected) != BRUCE_OK || selected == 8) return;
        bruce_result_t result = BRUCE_OK;
        if (selected < 2) result = desk__hold(e, selected ? -1 : 1, 0);
        else if (selected == 2) result = idasen__move(&e->desk, NULL, 0);
        else if (selected < 5) {
            int target = presets[selected - 3];
            if (target) result = desk__hold(e, 0, target);
            else (void)dialog__message(BRUCE_DIALOG_INFO, "IDASEN", "Save this height first");
        } else if (selected < 7) {
            current = idasen__height(&e->desk, &e->value);
            if (current < 0) result = current;
            else if (explorer__le16(e->value.data + 2)) result = BRUCE_ERR_BUSY;
            else {
                int saved[] = {presets[0], presets[1]};
                saved[selected - 5] = current;
                result = app_config__set_int_array("bluetooth", path, saved, 2);
                if (result == BRUCE_OK) memcpy(presets, saved, sizeof(saved));
            }
        }
        explorer__error(result);
    }
}

int bluetooth_explorer__desk(const char *action) {
    if (!action || (strcmp(action, "height") && strcmp(action, "up") &&
                    strcmp(action, "down") && strcmp(action, "stop"))) return BRUCE_ERR_INVALID_ARGUMENT;
    int result = bluetooth_gatt__open();
    if (result < 0) return result;
    idasen_t desk;
    value_t *value = NULL;
    if (!idasen__detect(&desk, result)) result = BRUCE_ERR_UNSUPPORTED;
    else if (!strcmp(action, "stop")) result = idasen__move(&desk, NULL, 0);
    else if ((value = memory__calloc(1, sizeof(*value))) == NULL) result = BRUCE_ERR_NO_MEMORY;
    else {
        int height = idasen__height(&desk, value);
        if (height < 0) result = height;
        else if (!strcmp(action, "height")) {
            stdio__printf("%d.%02d cm\n", height / 100, height % 100);
            result = BRUCE_OK;
        } else {
            result = idasen__move(&desk, value, !strcmp(action, "up") ? 1 : -1);
            if (result == BRUCE_OK) {
                result = runtime__delay(200);
                int stopped = idasen__move(&desk, NULL, 0);
                if (stopped != BRUCE_OK) result = stopped;
            }
        }
    }
    memory__free(value);
    bluetooth_gatt__close();
    return result;
}

static void explorer__browse(explorer_t *e, bool remote) {
    int service = -1;
    size_t selected = 0, parent = 0;
    for (;;) {
        int n = 0;
        bool watching = false;
        if (service < 0 && e->has_desk) {
            e->indices[n] = -3;
            e->choices[n++] = (bruce_dialog_choice_t){.label = "IKEA IDASEN"};
        }
        for (int i = 0; i < e->count; ++i) {
            item_t *item = &e->items[i];
            watching |= e->watching[i];
            bool root = item->service == i;
            if (remote ? !e->pinned[i] : service < 0 ? !root : root || item->service != service) continue;
            snprintf(e->labels[n], sizeof(e->labels[n]), "%s%s %s", e->watching[i] ? "* " : "",
                     e->flags[i], explorer__name(item));
            e->indices[n] = i;
            e->choices[n] = (bruce_dialog_choice_t){.label = e->labels[n]};
            ++n;
        }
        if (watching) {
            e->indices[n] = -1;
            e->choices[n++] = (bruce_dialog_choice_t){.label = "View monitor"};
        }
        e->indices[n] = -2;
        e->choices[n++] = (bruce_dialog_choice_t){.label = "Back"};
        if (selected >= n) selected = n - 1;
        const char *title = remote ? "BLE Remote" : service < 0 ? "Services" : explorer__name(&e->items[service]);
        const char *hint = remote && n == 1 ? "Add readouts in Explore services" : NULL;
        int i = explorer__choose(title, hint, e->choices, n, &selected) == BRUCE_OK ? e->indices[selected] : -2;
        if (i == -2) {
            if (service < 0) return;
            service = -1;
            selected = parent;
        } else if (i == -3) desk__menu(e);
        else if (i == -1) explorer__monitor(e);
        else if (e->items[i].service == i) {
            parent = selected;
            selected = 0;
            service = i;
        } else explorer__detail(e, i);
    }
}

static int explorer__terminal(explorer_t *e, bool remote, int index, bool monitor) {
    if (index < 0) {
        if (remote && e->has_desk) stdio__printf("IKEA IDASEN (bluetooth desk height)\n");
        for (int i = 0; i < e->count; ++i) {
            if (remote && !e->pinned[i]) continue;
            item_t *item = &e->items[i];
            stdio__printf("#%d service=%u %s %s %s%s\n", i, item->service, e->flags[i], item->uuid,
                          explorer__name(item) == item->uuid ? "" : explorer__name(item),
                          item->restricted ? " (reserved)" : "");
        }
        return BRUCE_OK;
    }
    bruce_result_t result = monitor ? bluetooth_gatt__watch(index, true) : bluetooth_gatt__read(index, &e->value);
    while (result == BRUCE_OK) {
        if (monitor) {
            result = bluetooth_gatt__take(&e->value);
            if (result == BRUCE_ERR_TIMEOUT) { result = runtime__delay(50); continue; }
            if (result != BRUCE_OK) break;
            stdio__printf("%llu ms ", (unsigned long long)e->value.time_ms);
        }
        explorer__format(e, &e->value, 0);
        stdio__printf("%s\n", e->text);
        if (!monitor) break;
    }
    return result;
}

int bluetooth_explorer__run(bool gui, bool remote, int index, bool monitor) {
    if (gui) (void)dialog__message_show(BRUCE_DIALOG_INFO, "BLE Explorer", "Discovering services...");
    int count = bluetooth_gatt__open();
    int result = count < 0 ? count : BRUCE_OK;
    explorer_t *e = count > 0 ? memory__calloc(1, sizeof(*e)) : NULL;
    if (count > 0 && !e) result = BRUCE_ERR_NO_MEMORY;
    if (e) {
        bluetooth__link_t link;
        result = bluetooth__link_status(&link);
        if (result == BRUCE_OK) {
            const uint8_t *a = link.device.address;
            snprintf(e->address, sizeof(e->address), "%u/%02X:%02X:%02X:%02X:%02X:%02X",
                     link.device.address_type, a[0], a[1], a[2], a[3], a[4], a[5]);
            snprintf(e->peer, sizeof(e->peer), "p%u_%02X%02X%02X%02X%02X%02X",
                     link.device.address_type, a[0], a[1], a[2], a[3], a[4], a[5]);
        }
        e->count = count;
        for (int i = 0; i < count && result == BRUCE_OK; ++i) {
            result = bluetooth_gatt__item(i, &e->items[i]);
            explorer__flags(e->flags[i], e->items[i].properties);
        }
        if (result == BRUCE_OK && (gui || remote)) {
            e->has_desk = idasen__detect(&e->desk, count);
            result = explorer__pins(e, false);
        }
        if (result == BRUCE_OK) {
            if (gui) explorer__browse(e, remote);
            else result = explorer__terminal(e, remote, index, monitor);
        }
        memory__free(e);
    }
    if (count >= 0) bluetooth_gatt__close();
    if (gui && result == BRUCE_ERR_NOT_FOUND)
        (void)dialog__message(BRUCE_DIALOG_INFO, "BLE Explorer", "Connect a device in BLE scan first");
    else if (gui) explorer__error(result);
    return result;
}
