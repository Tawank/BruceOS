#include "extmod_app.h"

static bool extmod_app__port_edit(bruce_external_port_t type, const char *title,
                                  bruce_external_port_wiring_t *wiring) {
    if (type == BRUCE_EXTERNAL_SPI) {
        const extmod_field_t fields[] = {
            {"CS GPIO", "Use a free GPIO", 0, 63, &wiring->cs, 0},
            {"Clock (kHz)", "100 to 40000", 100, 40000, &wiring->clock_khz, 0},
            {"SPI mode", "0 to 3", 0, 3, &wiring->mode, 0},
            {.label = "SCK GPIO", .fixed_value = wiring->sck},
            {.label = "MOSI GPIO", .fixed_value = wiring->mosi},
            {.label = "MISO GPIO", .fixed_value = wiring->miso},
        };
        return extmod_app__edit(title, "Board SPI bus, 3.3 V logic", fields, 6, "Save & enable");
    }
    const extmod_field_t fields[] = {
        {"Bruce RX GPIO", "Connect to module TX", 0, 63, &wiring->rx, 0},
        {"Bruce TX GPIO", "Connect to module RX", 0, 63, &wiring->tx, 0},
        {"Baud rate", "1200 to 460800", 1200, 460800, &wiring->baud, 0},
    };
    return extmod_app__edit(title, "3.3 V logic, common ground", fields, 3, "Save & enable");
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
    size_t selected = 0;
    for (;;) {
        bruce_external_port_wiring_t wiring;
        bool saved = external_modules__port_saved(type, &wiring);
        const bruce_dialog_choice_t options[] = {
            {.label = connector, .right_text = "Suggested"},
            {.label = saved ? "Edit saved wiring" : "Custom wiring"},
            {.label = "Test active profile"},
            {.label = "Back"},
            {.label = "Disable profile"},
        };
        if (extmod_app__choice(title, saved ? "Profile saved" : NULL, options, saved ? 5 : 4, &selected) != BRUCE_OK || selected == 3)
            return;
        if (selected == 2) {
            extmod_app__port_status(type, title);
            continue;
        }
        bruce_result_t result;
        if (selected == 4) {
            result = external_modules__port_save(type, NULL);
            if (result == BRUCE_OK) selected = 0;
        } else {
            if (selected == 0) wiring = preset;
            else if (!saved) {
                wiring = preset;
                wiring.rx = wiring.tx = wiring.cs = -1;
            }
            if (!extmod_app__port_edit(type, title, &wiring)) continue;
            result = external_modules__port_save(type, &wiring);
        }
        const char *message = result == BRUCE_OK ? "Saved. Restart to apply." :
                              result == BRUCE_ERR_BUSY ? "Pins or UART controller are already in use." :
                              result == BRUCE_ERR_INVALID_ARGUMENT ? "Check GPIO numbers and choose distinct pins." :
                              result__to_string(result);
        dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, title, message);
    }
}
