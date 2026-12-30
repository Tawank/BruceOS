#include "extmod_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/dialog.h"
#include "core_sdk/result.h"

static bruce_external_i2c_t extmod_app__i2c_enum(const char *type) {
    if (strcmp(type, "xl9555") == 0) return BRUCE_EXTERNAL_XL9555;
    if (strcmp(type, "aw9523") == 0) return BRUCE_EXTERNAL_AW9523;
    return BRUCE_EXTERNAL_I2C;
}

static const char *extmod_app__i2c_label(bruce_external_i2c_t type) {
    return type == BRUCE_EXTERNAL_XL9555   ? "XL9555 / PCA9555"
           : type == BRUCE_EXTERNAL_AW9523 ? "AW9523B"
                                           : "I2C device";
}

static void extmod_app__i2c_range(bruce_external_i2c_t type, int *low, int *high, const char **range) {
    if (type == BRUCE_EXTERNAL_XL9555) {
        *low = 32;
        *high = 39;
        *range = "32 to 39 (0x20-0x27)";
    } else if (type == BRUCE_EXTERNAL_AW9523) {
        *low = 88;
        *high = 91;
        *range = "88 to 91 (0x58-0x5B)";
    } else {
        *low = 8;
        *high = 119;
        *range = "8 to 119 (0x08-0x77)";
    }
}

static bool extmod_app__i2c_summary(const char *id, const char *type, char *out, size_t size) {
    bruce_external_i2c_t i2c = extmod_app__i2c_enum(type);
    bruce_external_i2c_wiring_t wiring;
    if (!external_modules__i2c_saved(id, i2c, &wiring)) return false;
    snprintf(out, size, "0x%02X", wiring.address);
    return true;
}

static bruce_external_i2c_t extmod_app__i2c_type_of(const char *id, bool *found) {
    for (int type = BRUCE_EXTERNAL_I2C; type <= BRUCE_EXTERNAL_AW9523; ++type) {
        bruce_external_i2c_wiring_t wiring;
        if (external_modules__i2c_saved(id, (bruce_external_i2c_t)type, &wiring)) {
            *found = true;
            return (bruce_external_i2c_t)type;
        }
    }
    *found = false;
    return BRUCE_EXTERNAL_I2C;
}

static void extmod_app__i2c_test(bruce_external_i2c_t type, const char *title) {
    unsigned levels;
    bruce_result_t result = external_modules__i2c_status(type, &levels);
    if (result != BRUCE_OK) {
        dialog__message(
            BRUCE_DIALOG_WARNING,
            title,
            result == BRUCE_ERR_NOT_FOUND ? "No response. Check the active profile, address and wiring."
                                          : result__to_string(result)
        );
    } else if (type == BRUCE_EXTERNAL_I2C) {
        dialog__message(BRUCE_DIALOG_SUCCESS, title, "The device acknowledged its I2C address.");
    } else {
        char labels[16][12];
        bruce_dialog_choice_t pins[17] = {0};
        for (size_t i = 0; i < 16; ++i) {
            snprintf(labels[i], sizeof(labels[i]), "P%u.%u", (unsigned)(i / 8), (unsigned)(i % 8));
            pins[i].label = labels[i];
            pins[i].right_text = (levels & (1u << i)) != 0 ? "High" : "Low";
        }
        pins[16].label = "Back";
        size_t selected = 0;
        (void)extmod_app__choice(title, "Current pin levels", pins, 17, &selected);
    }
}

/* The editor's "Module" row opens this chooser so the chip (and with it the
 * address range) can be changed in place; the caller's loop then rebuilds. */
static void extmod_app__i2c_choose(const extmod_chip_t *chips, size_t options, int *chip_index) {
    bruce_dialog_choice_t choices[6] = {0};
    for (size_t i = 0; i < options; ++i) choices[i].label = chips[i].label;
    size_t selected = (size_t)*chip_index;
    if (extmod_app__choice("Module", NULL, choices, options, &selected) == BRUCE_OK)
        *chip_index = (int)selected;
}

static void extmod_app__i2c_edit(char *id, size_t id_size, const extmod_chip_t *chips, size_t chip_count,
                                 int chip_index, bool is_new) {
    size_t options = chip_count < 6 ? chip_count : 6;
    bruce_external_i2c_t type = extmod_app__i2c_enum(chips[chip_index].type);
    bruce_external_i2c_wiring_t preset, wiring;
    if (external_modules__i2c_preset(type, &preset) == NULL) return;
    if (is_new || !external_modules__i2c_saved(id, type, &wiring)) wiring = preset;
    int shown = chip_index;
    for (;;) {
        if (chip_index != shown) { /* a different chip has its own range and default */
            type = extmod_app__i2c_enum(chips[chip_index].type);
            if (external_modules__i2c_preset(type, &preset) == NULL) return;
            wiring = preset;
            shown = chip_index;
        }
        const char *title = extmod_app__i2c_label(type);
        int low, high;
        const char *range;
        extmod_app__i2c_range(type, &low, &high, &range);
        char bus_name[20];
        extmod_app__i2c_bus_name(wiring.sda, wiring.scl, bus_name, sizeof(bus_name));
        extmod_field_t fields[] = {
            {.label = "I2C address",
             .range = range,
             .min = low,
             .max = high,
             .kind = EXTMOD_FIELD_NUMBER,
             .value = &wiring.address},
            {.label = "SDA GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &wiring.sda},
            {.label = "SCL GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &wiring.scl},
        };
        extmod_editor_t editor = {
            .title = title,
            .message = "3.3 V pull-ups, common ground",
            .fields = fields,
            .field_count = 3,
            .allow_preset = true,
            .allow_test = true,
            .allow_delete = !is_new,
            .module_label = chip_count > 1 ? chips[chip_index].label : NULL,
            .bus_label = bus_name,
            .bus_row = "I2C bus"
        };
        bruce_result_t result;
        switch (extmod_app__editor(&editor)) {
            case EXTMOD_ACTION_BACK: return;
            case EXTMOD_ACTION_MODULE: extmod_app__i2c_choose(chips, options, &chip_index); continue;
            case EXTMOD_ACTION_BUS: extmod_app__pick_i2c_bus(title, &wiring.sda, &wiring.scl); continue;
            case EXTMOD_ACTION_PRESET: wiring = preset; continue;
            case EXTMOD_ACTION_TEST: extmod_app__i2c_test(type, title); continue;
            case EXTMOD_ACTION_DELETE:
                result = external_modules__i2c_save(id, type, NULL);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
                    title,
                    result == BRUCE_OK ? "Removed. Applies after restart." : result__to_string(result)
                );
                return;
            case EXTMOD_ACTION_SAVE:
                if (is_new) external_modules__new_id(chips[chip_index].type, id, id_size);
                result = external_modules__i2c_save(id, type, &wiring);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
                    title,
                    result == BRUCE_OK         ? "Saved. Restart to apply."
                    : result == BRUCE_ERR_BUSY ? "A device already uses these pins or this address."
                    : result == BRUCE_ERR_INVALID_ARGUMENT ? "Enter an address in the shown range."
                                                           : result__to_string(result)
                );
                if (result == BRUCE_OK) return;
                continue;
        }
    }
}

static int extmod_app__i2c_index(const extmod_chip_t *chips, size_t chip_count, bruce_external_i2c_t type) {
    for (size_t c = 0; c < chip_count; ++c)
        if (extmod_app__i2c_enum(chips[c].type) == type) return (int)c;
    return 0;
}

void extmod_app__i2c(const char *title, const extmod_chip_t *chips, size_t chip_count) {
    if (external_modules__i2c_preset(BRUCE_EXTERNAL_I2C, NULL) == NULL) {
        dialog__message(BRUCE_DIALOG_INFO, title, "This board has no external I2C wiring preset.");
        return;
    }
    for (;;) {
        char id[BRUCE_EXTERNAL_ID_MAX] = "";
        extmod_pick_t pick = extmod_app__instance_list(
            title, chips, chip_count, extmod_app__i2c_summary, NULL, 0, id, sizeof(id), NULL
        );
        if (pick == EXTMOD_PICK_BACK) return;
        if (pick == EXTMOD_PICK_ADD) {
            extmod_app__i2c_edit(id, sizeof(id), chips, chip_count, 0, true);
        } else {
            bool found = false;
            bruce_external_i2c_t type = extmod_app__i2c_type_of(id, &found);
            if (found)
                extmod_app__i2c_edit(id, sizeof(id), chips, chip_count,
                                     extmod_app__i2c_index(chips, chip_count, type), false);
        }
    }
}

/* ---- I2C bus (board or extmod, hardware or bit-bang) ---------------------- */

void extmod_app__i2c_bus_name(int sda, int scl, char *out, size_t size) {
    bruce_external_i2c_bus_t buses[8];
    size_t count = external_modules__i2c_buses(buses, 8);
    for (size_t i = 0; i < count; ++i)
        if (buses[i].sda == sda && buses[i].scl == scl) {
            snprintf(out, size, "%s", buses[i].name);
            return;
        }
    snprintf(out, size, "Choose");
}

bool extmod_app__pick_i2c_bus(const char *title, int *sda, int *scl) {
    enum { capacity = 8 };
    struct {
        bruce_external_i2c_bus_t buses[capacity];
        char rights[capacity][20];
        bruce_dialog_choice_t choices[capacity + 1];
    } *view = calloc(1, sizeof(*view));
    if (view == NULL) return false;
    size_t count = external_modules__i2c_buses(view->buses, capacity);
    size_t selected = 0;
    for (size_t i = 0; i < count; ++i) {
        snprintf(view->rights[i], sizeof(view->rights[i]), "%d/%d%s", view->buses[i].sda,
                 view->buses[i].scl, view->buses[i].software ? " soft" : "");
        view->choices[i].label = view->buses[i].name;
        view->choices[i].right_text = view->rights[i];
        view->choices[i].icon_name = view->buses[i].from_board ? "ip-network" : "expansion-card";
        if (view->buses[i].sda == *sda && view->buses[i].scl == *scl) selected = i;
    }
    bool chosen = false;
    if (count == 0) {
        dialog__message(BRUCE_DIALOG_INFO, title, "No I2C bus. Add one under 'I2C bus' first.");
    } else {
        size_t back = count;
        view->choices[count].label = "Back";
        if (extmod_app__choice(title, "SDA/SCL", view->choices, count + 1, &selected) == BRUCE_OK &&
            selected != back) {
            *sda = view->buses[selected].sda;
            *scl = view->buses[selected].scl;
            chosen = true;
        }
    }
    free(view);
    return chosen;
}

static bool extmod_app__i2c_bus_summary(const char *id, const char *type, char *out, size_t size) {
    (void)type;
    bruce_external_i2c_bus_t bus;
    if (!external_modules__i2c_bus_saved(id, &bus)) return false;
    snprintf(out, size, "%d/%d%s", bus.sda, bus.scl, bus.software ? " soft" : "");
    return true;
}

static void extmod_app__i2c_bus_view(const bruce_external_i2c_bus_t *board) {
    bruce_external_i2c_bus_t bus = *board;
    extmod_field_t fields[] = {
        {.label = "SDA GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &bus.sda},
        {.label = "SCL GPIO", .kind = EXTMOD_FIELD_READONLY, .value = &bus.scl},
    };
    extmod_editor_t editor = {
        .title = "I2C bus", .message = "Defined by this board", .fields = fields, .field_count = 2,
        .read_only = true
    };
    extmod_app__editor(&editor);
}

static const char *const extmod_app__i2c_bus_modes[] = {"Hardware controller", "Software (bit-bang)"};

static void extmod_app__i2c_bus_edit(const char *id, bool is_new) {
    bruce_external_i2c_bus_t bus = {.sda = -1, .scl = -1};
    if (!is_new) external_modules__i2c_bus_saved(id, &bus);
    int mode = bus.software ? 1 : 0;
    for (;;) {
        extmod_field_t fields[] = {
            {.label = "Type",     .kind = EXTMOD_FIELD_ENUM,    .value = &mode,
             .options = extmod_app__i2c_bus_modes, .option_count = 2},
            {.label = "SDA GPIO", .kind = EXTMOD_FIELD_PIN_OUT, .value = &bus.sda},
            {.label = "SCL GPIO", .kind = EXTMOD_FIELD_PIN_OUT, .value = &bus.scl},
        };
        extmod_editor_t editor = {
            .title = "I2C bus",
            .message = mode ? "Bit-banged on these pins; no controller used"
                            : "Bus pins; I2C controller auto-assigned",
            .fields = fields,
            .field_count = 3,
            .allow_delete = !is_new
        };
        bruce_result_t result;
        switch (extmod_app__editor(&editor)) {
            case EXTMOD_ACTION_BACK: return;
            case EXTMOD_ACTION_MODULE:
            case EXTMOD_ACTION_BUS:
            case EXTMOD_ACTION_PRESET:
            case EXTMOD_ACTION_TEST: continue;
            case EXTMOD_ACTION_DELETE:
                result = external_modules__i2c_bus_save(id, NULL);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, "I2C bus",
                    result == BRUCE_OK ? "Removed. Applies after restart." : result__to_string(result)
                );
                return;
            case EXTMOD_ACTION_SAVE:
                bus.software = mode != 0;
                result = external_modules__i2c_bus_save(id, &bus);
                dialog__message(
                    result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, "I2C bus",
                    result == BRUCE_OK                     ? "Saved. Restart to apply."
                    : result == BRUCE_ERR_INVALID_ARGUMENT ? "Choose distinct SDA/SCL GPIOs."
                                                           : result__to_string(result)
                );
                if (result == BRUCE_OK) return;
                continue;
        }
    }
}

void extmod_app__i2c_bus(void) {
    const extmod_chip_t chips[] = {
        {"I2C bus", "i2cbus"}
    };
    bruce_external_i2c_bus_t all[8];
    bruce_external_i2c_bus_t board[8];
    char details[8][20];
    extmod_builtin_t builtins[8];
    for (;;) {
        size_t total = external_modules__i2c_buses(all, 8);
        size_t nb = 0;
        for (size_t i = 0; i < total; ++i) {
            if (!all[i].from_board) continue;
            board[nb] = all[i];
            snprintf(details[nb], sizeof(details[nb]), "%d/%d", all[i].sda, all[i].scl);
            builtins[nb].label = board[nb].name;
            builtins[nb].detail = details[nb];
            ++nb;
        }
        char id[BRUCE_EXTERNAL_ID_MAX];
        size_t index = 0;
        extmod_pick_t pick = extmod_app__instance_list(
            "I2C bus", chips, 1, extmod_app__i2c_bus_summary, nb ? builtins : NULL, nb, id, sizeof(id), &index
        );
        if (pick == EXTMOD_PICK_BACK) return;
        if (pick == EXTMOD_PICK_BUILTIN) {
            if (index < nb) extmod_app__i2c_bus_view(&board[index]);
            continue;
        }
        if (pick == EXTMOD_PICK_ADD) external_modules__new_id("i2cbus", id, sizeof(id));
        extmod_app__i2c_bus_edit(id, pick == EXTMOD_PICK_ADD);
    }
}
