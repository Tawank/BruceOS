#include "extmod_app.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/dialog.h"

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
            .module_label = chip_count > 1 ? chips[chip_index].label : NULL
        };
        bruce_result_t result;
        switch (extmod_app__editor(&editor)) {
            case EXTMOD_ACTION_BACK: return;
            case EXTMOD_ACTION_MODULE: extmod_app__i2c_choose(chips, options, &chip_index); continue;
            case EXTMOD_ACTION_BUS: continue; /* no SPI bus row for I2C */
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
