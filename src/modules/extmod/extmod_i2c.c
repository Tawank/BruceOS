#include "extmod_app.h"

#include <stdio.h>

#include "core_sdk/dialog.h"

static void extmod_app__i2c_test(bruce_external_i2c_t type, const char *title) {
    unsigned levels;
    bruce_result_t result = external_modules__i2c_status(type, &levels);
    if (result != BRUCE_OK) {
        const char *message = result == BRUCE_ERR_NOT_FOUND ?
            "No response. Check the active profile, address and wiring." : result__to_string(result);
        dialog__message(BRUCE_DIALOG_WARNING, title, message);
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

void extmod_app__i2c(bruce_external_i2c_t type, const char *title) {
    bruce_external_i2c_wiring_t preset;
    const char *connector = external_modules__i2c_preset(type, &preset);
    if (connector == NULL) {
        dialog__message(BRUCE_DIALOG_INFO, title, "This board has no external I2C wiring preset.");
        return;
    }
    for (;;) {
        bruce_external_i2c_wiring_t wiring = preset;
        bool saved = external_modules__i2c_saved(type, &wiring);
        char address[16];
        snprintf(address, sizeof(address), "0x%02X", wiring.address);
        const bruce_dialog_choice_t choices[] = {
            {.label = connector, .right_text = address},
            {.label = "Set address"},
            {.label = "Test active device"},
            {.label = "Back"},
            {.label = "Disable profile"},
        };
        size_t selected = 0;
        if (extmod_app__choice(title, NULL, choices, saved ? 5 : 4, &selected) != BRUCE_OK || selected == 3) return;
        if (selected == 2) {
            extmod_app__i2c_test(type, title);
            continue;
        }
        if (selected == 1) {
            int low = 8, high = 119;
            const char *range = "8 to 119 (0x08-0x77)";
            if (type == BRUCE_EXTERNAL_XL9555) {
                low = 32;
                high = 39;
                range = "32 to 39 (0x20-0x27)";
            } else if (type == BRUCE_EXTERNAL_AW9523) {
                low = 88;
                high = 91;
                range = "88 to 91 (0x58-0x5B)";
            }
            bruce_result_t result = extmod_app__number("I2C address (decimal)", range, low, high, &wiring.address);
            if (result == BRUCE_ERR_INVALID_ARGUMENT)
                dialog__message(BRUCE_DIALOG_ERROR, title, "Enter a whole number in the shown range.");
            if (result != BRUCE_OK) continue;
        }
        if (selected != 4) {
            char instructions[160];
            snprintf(instructions, sizeof(instructions),
                     "SDA -> GPIO %d\nSCL -> GPIO %d\nAddress 0x%02X\nUse 3.3 V pull-ups and common ground.",
                     wiring.sda, wiring.scl, wiring.address);
            if (dialog__message(BRUCE_DIALOG_INFO, title, instructions) != BRUCE_OK) continue;
            const bruce_dialog_choice_t actions[] = {{.label = "Save & enable"}, {.label = "Back"}};
            size_t action = 1;
            if (extmod_app__choice(title, "Applies after restart", actions, 2, &action) != BRUCE_OK || action != 0)
                continue;
        }
        bruce_result_t result = external_modules__i2c_save(type, selected == 4 ? NULL : &wiring);
        const char *message = result == BRUCE_OK ? "Saved. Restart to apply." :
                              result == BRUCE_ERR_BUSY ? "A device already uses these pins or this address." :
                              result__to_string(result);
        dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, title, message);
    }
}
