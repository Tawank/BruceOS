#include "extmod_app.h"

#include <stdio.h>

#include "core_sdk/dialog.h"

static bool extmod_app__gps_edit(bruce_gps_wiring_t *wiring) {
    const extmod_field_t fields[] = {
        {"Bruce RX GPIO", "Connect to GPS TX", 0, 63, &wiring->rx, 0},
        {"Bruce TX GPIO", "-1 for receive only", -1, 63, &wiring->tx, 0},
        {"Baud rate", "1200 to 460800", 1200, 460800, &wiring->baud, 0},
    };
    return extmod_app__edit("GPS wiring", "3.3 V logic, common ground", fields, 3, "Review wiring");
}

static void extmod_app__review(const bruce_gps_wiring_t *wiring) {
    char rx[48], tx[48], baud[20];
    snprintf(rx, sizeof(rx), "GPS TX -> GPIO %d (Bruce RX)", wiring->rx);
    if (wiring->tx >= 0)
        snprintf(tx, sizeof(tx), "GPS RX -> GPIO %d (Bruce TX)", wiring->tx);
    else
        snprintf(tx, sizeof(tx), "GPS RX unconnected");
    snprintf(baud, sizeof(baud), "%d baud", wiring->baud);
    const bruce_dialog_choice_t actions[] = {
        {.label = "Wiring instructions"}, {.label = "Test wiring"}, {.label = "Save & enable"}, {.label = "Back"},
    };
    for (;;) {
        size_t selected = 0;
        if (extmod_app__choice("GPS wiring", baud, actions, 4, &selected) != BRUCE_OK || selected == 3) return;
        if (selected == 0) {
            char instructions[220];
            snprintf(instructions, sizeof(instructions),
                     "%s\n%s\nGPS GND -> board GND\nUse 3.3 V UART logic and a supply rated for your GPS module.",
                     rx, tx);
            dialog__message(BRUCE_DIALOG_INFO, "GPS wiring", instructions);
        } else if (selected == 1) {
            dialog__message_show(BRUCE_DIALOG_INFO, "GPS test", "Listening for NMEA...");
            bruce_result_t result = external_modules__gps_test(wiring);
            const char *message = result == BRUCE_OK ? "GPS receiver detected" :
                                  result == BRUCE_ERR_TIMEOUT ? "No NMEA received. Check wiring and baud rate." :
                                  result__to_string(result);
            dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_WARNING, "GPS test", message);
        } else {
            bruce_result_t result = external_modules__gps_save(wiring);
            dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, "External GPS",
                            result == BRUCE_OK ? "Saved. The receiver will be enabled after restart." :
                                                 result__to_string(result));
            if (result == BRUCE_OK) return;
        }
    }
}

void extmod_app__gps(void) {
    bruce_gps_wiring_t preset;
    const char *connector = external_modules__gps_preset(&preset);
    if (connector == NULL) {
        dialog__message(BRUCE_DIALOG_INFO, "External Modules", "External GPS wiring is unavailable for this board.");
        return;
    }

    size_t selected = 0;
    for (;;) {
        bruce_gps_wiring_t saved;
        bool configured = external_modules__gps_saved(&saved);
        const bruce_dialog_choice_t choices[] = {
            {.label = connector, .right_text = "Recommended"},
            {.label = "Custom wiring"},
            {.label = "Back"},
            {.label = "Saved wiring"},
            {.label = "Disable external GPS"},
        };
        if (extmod_app__choice("GPS (UART)", configured ? "Wiring saved" : NULL, choices,
                           configured ? 5 : 3, &selected) != BRUCE_OK || selected == 2) return;
        if (selected == 4) {
            bruce_result_t result = external_modules__gps_save(NULL);
            dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, "External GPS",
                            result == BRUCE_OK ? "External GPS will be disabled after restart." : result__to_string(result));
            selected = 0;
            continue;
        }
        bruce_gps_wiring_t wiring = selected == 3 ? saved : preset;
        if (selected == 1) {
            wiring = configured ? saved : (bruce_gps_wiring_t){.rx = -1, .tx = -1, .baud = preset.baud};
            if (!extmod_app__gps_edit(&wiring)) continue;
        }
        extmod_app__review(&wiring);
    }
}

static void extmod_app__radio_status(bruce_external_radio_t radio, const char *title) {
    bool builtin = false;
    bruce_result_t result = external_modules__radio_status(radio, &builtin);
    const char *message = result == BRUCE_OK ? (builtin ? "Board radio detected" : "External radio detected") :
                          result == BRUCE_ERR_NOT_FOUND ? "Radio not detected. Check wiring and restart." :
                          result__to_string(result);
    dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_INFO, title, message);
}

static void extmod_app__radio_save(bruce_external_radio_t radio, const bruce_radio_wiring_t *wiring,
                                   const char *title) {
    bruce_result_t result = external_modules__radio_wiring_save(radio, wiring);
    const char *message = result == BRUCE_OK ? "Saved. Restart to apply." :
                          result == BRUCE_ERR_BUSY ? "A saved profile already uses these pins." :
                          result__to_string(result);
    dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, title, message);
}

void extmod_app__radio(bruce_external_radio_t radio) {
    const char *title = radio == BRUCE_EXTERNAL_CC1101 ? "CC1101" : "NRF24";
    const char *control = radio == BRUCE_EXTERNAL_CC1101 ? "GDO0 GPIO" : "CE GPIO";
    bruce_radio_wiring_t pins;
    const char *preset = external_modules__radio_preset(&pins);
    if (preset == NULL) {
        bool builtin = false;
        bruce_result_t result = external_modules__radio_status(radio, &builtin);
        const char *message = !builtin ? "External wiring is unavailable for this board." :
                              result == BRUCE_OK ? "Board radio detected" :
                              result == BRUCE_ERR_NOT_FOUND ? "Board wiring is defined. Radio not detected." :
                              result__to_string(result);
        dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_INFO, title, message);
        return;
    }
    size_t selected = 0;
    for (;;) {
        bruce_external_radio_t saved;
        bruce_radio_wiring_t wiring;
        bool configured = external_modules__radio_wiring_saved(&saved, &wiring) && saved == radio;
        const bruce_dialog_choice_t choices[] = {
            {.label = preset, .right_text = "Suggested"},
            {.label = configured ? "Edit saved wiring" : "Custom wiring"},
            {.label = "Test active radio"},
            {.label = "Back"},
            {.label = "Disable external radio"},
        };
        if (extmod_app__choice(title, configured ? "Profile saved" : NULL, choices, configured ? 5 : 4,
                               &selected) != BRUCE_OK || selected == 3) return;
        if (selected == 2) {
            extmod_app__radio_status(radio, title);
            continue;
        }
        if (selected == 4) {
            extmod_app__radio_save(radio, NULL, title);
            selected = 0;
            continue;
        }

        if (selected == 0) wiring = pins;
        else if (!configured) {
            wiring = pins;
            wiring.cs = wiring.control = -1;
        }
        const extmod_field_t fields[] = {
            {"CS GPIO", "Use a free GPIO and CS pull-up", 0, 63, &wiring.cs, 0},
            {control, "Use a free GPIO", 0, 63, &wiring.control, 0},
            {.label = "SCK GPIO", .fixed_value = wiring.sck},
            {.label = "MOSI GPIO", .fixed_value = wiring.mosi},
            {.label = "MISO GPIO", .fixed_value = wiring.miso},
        };
        if (extmod_app__edit(title, "Board SPI bus, 3.3 V logic", fields, 5, "Save & enable"))
            extmod_app__radio_save(radio, &wiring, title);
    }
}
