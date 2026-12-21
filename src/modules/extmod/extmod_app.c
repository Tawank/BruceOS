#include "extmod_app.h"

#include <stdio.h>
#include <stdlib.h>

#include "core_sdk/dialog.h"
#include "core_sdk/external_modules.h"

static bruce_result_t extmod_app__custom(bruce_gps_wiring_t *wiring, bruce_gps_wiring_t preset) {
    char first[16], second[16];
    snprintf(first, sizeof(first), "GPIO %d", preset.rx);
    snprintf(second, sizeof(second), "GPIO %d", preset.tx);
    const bruce_dialog_choice_t rx_choices[] = {{.label = first}, {.label = second}};
    size_t index = 0;
    bruce_result_t result = dialog__choice("Bruce RX", "Connect to GPS TX", rx_choices, 2, &index);
    if (result != BRUCE_OK) return result;
    wiring->rx = index == 0 ? preset.rx : preset.tx;

    const bruce_dialog_choice_t tx_choices[] = {
        {.label = index == 0 ? second : first}, {.label = "Unconnected"},
    };
    result = dialog__choice("Bruce TX", "Connect to GPS RX", tx_choices, 2, &index);
    if (result != BRUCE_OK) return result;
    wiring->tx = index == 0 ? (wiring->rx == preset.rx ? preset.tx : preset.rx) : -1;

    const int baud_rates[] = {4800, 9600, 19200, 38400, 57600, 115200};
    const bruce_dialog_choice_t baud_choices[] = {
        {.label = "4800"}, {.label = "9600"}, {.label = "19200"},
        {.label = "38400"}, {.label = "57600"}, {.label = "115200"}, {.label = "Custom baud"},
    };
    result = dialog__choice("GPS baud rate", NULL, baud_choices, 7, &index);
    if (result != BRUCE_OK) return result;
    if (index < sizeof(baud_rates) / sizeof(baud_rates[0])) {
        wiring->baud = baud_rates[index];
        return BRUCE_OK;
    }

    char initial[16], value[16], *end;
    snprintf(initial, sizeof(initial), "%d", wiring->baud);
    result = dialog__number_input("GPS baud rate", "1200 to 460800", initial, value, sizeof(value));
    if (result != BRUCE_OK) return result;
    long baud = strtol(value, &end, 10);
    if (*end != '\0' || baud < 1200 || baud > 460800) return BRUCE_ERR_INVALID_ARGUMENT;
    wiring->baud = (int)baud;
    return BRUCE_OK;
}

static void extmod_app__review(const bruce_gps_wiring_t *wiring) {
    char rx[48], tx[48], baud[20];
    snprintf(rx, sizeof(rx), "GPS TX → GPIO %d (Bruce RX)", wiring->rx);
    if (wiring->tx >= 0)
        snprintf(tx, sizeof(tx), "GPS RX → GPIO %d (Bruce TX)", wiring->tx);
    else
        snprintf(tx, sizeof(tx), "GPS RX unconnected");
    snprintf(baud, sizeof(baud), "%d baud", wiring->baud);
    const bruce_dialog_choice_t actions[] = {
        {.label = "Wiring instructions"}, {.label = "Test wiring"}, {.label = "Save & enable"},
    };
    for (;;) {
        size_t selected = 0;
        if (dialog__choice("GPS wiring", baud, actions, 3, &selected) != BRUCE_OK) return;
        if (selected == 0) {
            char instructions[220];
            snprintf(instructions, sizeof(instructions),
                     "%s\n%s\nGPS GND → board GND\nUse 3.3 V UART logic and a supply rated for your GPS module.",
                     rx, tx);
            dialog__message(BRUCE_DIALOG_INFO, "GPS wiring", instructions);
        } else if (selected == 1) {
            dialog__message_show(BRUCE_DIALOG_INFO, "GPS test", "Listening for NMEA…");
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

static int extmod_app__gps(void) {
    bruce_gps_wiring_t preset;
    const char *connector = external_modules__gps_preset(&preset);
    if (connector == NULL) {
        dialog__message(BRUCE_DIALOG_INFO, "External Modules", "External GPS wiring is unavailable for this board.");
        return 0;
    }

    size_t selected = 0;
    for (;;) {
        bruce_gps_wiring_t saved;
        bool configured = external_modules__gps_saved(&saved);
        const bruce_dialog_choice_t choices[] = {
            {.label = connector, .right_text = "Recommended"},
            {.label = "Custom wiring"},
            {.label = "Saved wiring"},
            {.label = "Disable external GPS"},
        };
        if (dialog__choice("GPS (UART)", configured ? "Wiring saved" : NULL, choices,
                           configured ? 4 : 2, &selected) != BRUCE_OK) return 0;
        if (selected == 3) {
            bruce_result_t result = external_modules__gps_save(NULL);
            dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, "External GPS",
                            result == BRUCE_OK ? "External GPS will be disabled after restart." : result__to_string(result));
            selected = 0;
            continue;
        }
        bruce_gps_wiring_t wiring = selected == 2 ? saved : preset;
        if (selected == 1) {
            if (configured) wiring = saved;
            bruce_result_t result = extmod_app__custom(&wiring, preset);
            if (result == BRUCE_ERR_INVALID_ARGUMENT)
                dialog__message(BRUCE_DIALOG_ERROR, "GPS baud rate", "Enter a whole number from 1200 to 460800.");
            if (result != BRUCE_OK) continue;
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

static void extmod_app__radio_save(bruce_external_radio_t radio, bool swap, const char *title) {
    bruce_result_t result = external_modules__radio_save(radio, swap);
    const char *message = result == BRUCE_OK ? "Saved. Restart to apply." :
                          result == BRUCE_ERR_BUSY ? "A saved profile already uses these pins." :
                          result__to_string(result);
    dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, title, message);
}

static void extmod_app__radio(bruce_external_radio_t radio) {
    const char *title = radio == BRUCE_EXTERNAL_CC1101 ? "CC1101" : "NRF24";
    const char *control = radio == BRUCE_EXTERNAL_CC1101 ? "GDO0" : "CE";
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
    for (;;) {
        bruce_external_radio_t saved;
        bool swapped;
        bool configured = external_modules__radio_saved(&saved, &swapped) && saved == radio;
        const bruce_dialog_choice_t choices[] = {
            {.label = preset, .right_text = "Recommended"},
            {.label = "Custom wiring"},
            {.label = "Test active radio"},
            {.label = "Disable external radio"},
        };
        size_t selected = 0;
        if (dialog__choice(title, configured ? "Wiring saved" : NULL, choices, configured ? 4 : 3,
                           &selected) != BRUCE_OK) return;
        if (selected == 2) {
            extmod_app__radio_status(radio, title);
            continue;
        }
        if (selected == 3) {
            extmod_app__radio_save(BRUCE_EXTERNAL_RADIO_DISABLED, false, title);
            continue;
        }
        bool swap = false;
        if (selected == 1) {
            char first[24], second[24];
            snprintf(first, sizeof(first), "CS on GPIO %d", pins.cs);
            snprintf(second, sizeof(second), "CS on GPIO %d", pins.control);
            const bruce_dialog_choice_t options[] = {{.label = first}, {.label = second}};
            size_t pin = configured && swapped ? 1 : 0;
            if (dialog__choice(title, "Choose chip select", options, 2, &pin) != BRUCE_OK) continue;
            swap = pin == 1;
        }
        char wiring[250];
        snprintf(wiring, sizeof(wiring),
                 "SCK → CLK (GPIO %d)\nMOSI → CMD (GPIO %d)\nMISO → DAT0 (GPIO %d)\n"
                 "CS → GPIO %d\n%s → GPIO %d\n3.3 V and GND\nUse a 10k pull-up on CS.",
                 pins.sck, pins.mosi, pins.miso, swap ? pins.control : pins.cs,
                 control, swap ? pins.cs : pins.control);
        if (dialog__message(BRUCE_DIALOG_INFO, title, wiring) != BRUCE_OK) continue;
        const bruce_dialog_choice_t actions[] = {{.label = "Save & enable"}, {.label = "Back"}};
        size_t action = 1;
        if (dialog__choice(title, "Applies after restart", actions, 2, &action) == BRUCE_OK && action == 0)
            extmod_app__radio_save(radio, swap, title);
    }
}

static void extmod_app__pins(void) {
    bruce_external_pin_info_t pins[16];
    bruce_dialog_choice_t choices[16] = {0};
    size_t count = external_modules__pins(pins, sizeof(pins) / sizeof(pins[0]));
    if (count == 0) {
        dialog__message(BRUCE_DIALOG_INFO, "External pins", "No external pins are listed for this board.");
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        choices[i].label = pins[i].label;
        choices[i].right_text = pins[i].owner != NULL ? pins[i].owner : "Free";
    }
    size_t selected = 0;
    (void)dialog__choice("External pins", NULL, choices, count, &selected);
}

static bruce_result_t extmod_app__number(const char *title, const char *range, int low, int high, int *setting) {
    char initial[16], value[16], *end;
    snprintf(initial, sizeof(initial), "%d", *setting);
    bruce_result_t result = dialog__number_input(title, range, initial, value, sizeof(value));
    if (result != BRUCE_OK) return result;
    long number = strtol(value, &end, 10);
    if (end == value || *end != '\0' || number < low || number > high) return BRUCE_ERR_INVALID_ARGUMENT;
    *setting = (int)number;
    return BRUCE_OK;
}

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

static void extmod_app__port(bruce_external_port_t type, const char *title) {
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

int extmod_app_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    const bruce_dialog_choice_t modules[] = {
        {.label = "GPS (UART)"}, {.label = "CC1101"}, {.label = "NRF24"},
        {.label = "UART"}, {.label = "SPI"}, {.label = "CH9329"}, {.label = "Pins"},
    };
    size_t selected = 0;
    while (dialog__choice("External Modules", NULL, modules, sizeof(modules) / sizeof(modules[0]), &selected) == BRUCE_OK) {
        if (selected == 0) (void)extmod_app__gps();
        else if (selected <= 2) extmod_app__radio(selected == 1 ? BRUCE_EXTERNAL_CC1101 : BRUCE_EXTERNAL_NRF24);
        else if (selected == 6) extmod_app__pins();
        else extmod_app__port((bruce_external_port_t)(selected - 3), modules[selected].label);
    }
    return 0;
}
