#include "extmod_app.h"

#include <stdio.h>

#include "core_sdk/dialog.h"

static bruce_result_t extmod_app__port_custom(bruce_external_port_t type, bruce_external_port_wiring_t *wiring,
                                             const bruce_external_port_wiring_t *preset) {
    if (type != BRUCE_EXTERNAL_SPI) {
        char first[16], second[16];
        snprintf(first, sizeof(first), "GPIO %d", preset->rx);
        snprintf(second, sizeof(second), "GPIO %d", preset->tx);
        const bruce_dialog_choice_t choices[] = {{.label = first}, {.label = second}};
        size_t selected = wiring->rx == preset->rx ? 0 : 1;
        bruce_result_t result = dialog__choice("Bruce RX", "Connect to module TX", choices, 2, &selected);
        if (result != BRUCE_OK) return result;
        wiring->rx = selected == 0 ? preset->rx : preset->tx;
        wiring->tx = selected == 0 ? preset->tx : preset->rx;
        return extmod_app__number("UART baud rate", "1200 to 460800", 1200, 460800, &wiring->baud);
    }

    if (preset->alternate_cs >= 0 && preset->alternate_cs != preset->cs) {
        char first[16], second[16];
        snprintf(first, sizeof(first), "GPIO %d", preset->cs);
        snprintf(second, sizeof(second), "GPIO %d", preset->alternate_cs);
        const bruce_dialog_choice_t choices[] = {{.label = first}, {.label = second}};
        size_t selected = wiring->cs == preset->cs ? 0 : 1;
        bruce_result_t result = dialog__choice("SPI chip select", NULL, choices, 2, &selected);
        if (result != BRUCE_OK) return result;
        wiring->cs = selected == 0 ? preset->cs : preset->alternate_cs;
    }
    bruce_result_t result = extmod_app__number("SPI clock (kHz)", "100 to 40000", 100, 40000, &wiring->clock_khz);
    if (result != BRUCE_OK) return result;
    return extmod_app__number("SPI mode", "0 to 3", 0, 3, &wiring->mode);
}

static void extmod_app__port_status(bruce_external_port_t type, const char *title) {
    bruce_result_t result = external_modules__port_status(type);
    const char *message = result__to_string(result);
    if (result == BRUCE_OK) {
        if (type == BRUCE_EXTERNAL_CH9329) message = "CH9329 responded to the chip information request.";
        else if (type == BRUCE_EXTERNAL_SPI) message = "SPI bus and chip select opened successfully.";
        else message = "UART opened successfully.";
    } else if (result == BRUCE_ERR_NOT_FOUND) {
        message = "No active profile. Save wiring and restart.";
    } else if (result == BRUCE_ERR_TIMEOUT) {
        message = "No CH9329 reply. Check power, wiring and baud.";
    }
    dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_INFO, title, message);
}

void extmod_app__port(bruce_external_port_t type, const char *title) {
    bruce_external_port_wiring_t preset;
    const char *connector = external_modules__port_preset(type, &preset);
    if (connector == NULL) {
        dialog__message(BRUCE_DIALOG_INFO, title, "This board has no wiring preset for this module.");
        return;
    }
    for (;;) {
        bruce_external_port_wiring_t wiring;
        bool saved = external_modules__port_saved(type, &wiring);
        const bruce_dialog_choice_t options[] = {
            {.label = connector, .right_text = "Preset"},
            {.label = "Custom wiring", .right_text = saved ? "Saved" : NULL},
            {.label = "Test active profile"},
            {.label = "Disable profile"},
        };
        size_t selected = 0;
        if (dialog__choice(title, NULL, options, saved ? 4 : 3, &selected) != BRUCE_OK) return;
        if (selected == 2) {
            extmod_app__port_status(type, title);
            continue;
        }
        bruce_result_t result;
        if (selected == 3) {
            result = external_modules__port_save(type, NULL);
        } else {
            if (!saved || selected == 0) wiring = preset;
            if (selected == 1) {
                result = extmod_app__port_custom(type, &wiring, &preset);
                if (result == BRUCE_ERR_INVALID_ARGUMENT)
                    dialog__message(BRUCE_DIALOG_ERROR, title, "Enter a whole number in the shown range.");
                if (result != BRUCE_OK) continue;
            }

            char instructions[220];
            if (type == BRUCE_EXTERNAL_SPI) {
                snprintf(instructions, sizeof(instructions),
                         "SCK → GPIO %d\nMOSI → GPIO %d\nMISO → GPIO %d\nCS → GPIO %d\n"
                         "%d kHz, mode %d\nUse 3.3 V logic, common ground and a CS pull-up.",
                         wiring.sck, wiring.mosi, wiring.miso, wiring.cs, wiring.clock_khz, wiring.mode);
            } else {
                snprintf(instructions, sizeof(instructions),
                         "Module TX → GPIO %d (Bruce RX)\nModule RX → GPIO %d (Bruce TX)\n"
                         "%d baud, 8N1\nUse 3.3 V logic and common ground.", wiring.rx, wiring.tx, wiring.baud);
            }
            if (dialog__message(BRUCE_DIALOG_INFO, title, instructions) != BRUCE_OK) continue;
            const bruce_dialog_choice_t actions[] = {{.label = "Save & enable"}, {.label = "Back"}};
            size_t action = 1;
            if (dialog__choice(title, "Applies after restart", actions, 2, &action) != BRUCE_OK || action != 0)
                continue;
            result = external_modules__port_save(type, &wiring);
        }
        const char *message = result == BRUCE_OK ? "Saved. Restart to apply." :
                              result == BRUCE_ERR_BUSY ? "A board device or saved profile uses these pins." :
                              result__to_string(result);
        dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, title, message);
    }
}

