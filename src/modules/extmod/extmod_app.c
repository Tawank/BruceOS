#include "extmod_app.h"

#include <stdio.h>
#include <stdlib.h>

#include "core_sdk/dialog.h"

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

bruce_result_t extmod_app__number(const char *title, const char *range, int low, int high, int *setting) {
    char initial[16], value[16], *end;
    snprintf(initial, sizeof(initial), "%d", *setting);
    bruce_result_t result = dialog__number_input(title, range, initial, value, sizeof(value));
    if (result != BRUCE_OK) return result;
    long number = strtol(value, &end, 10);
    if (end == value || *end != '\0' || number < low || number > high) return BRUCE_ERR_INVALID_ARGUMENT;
    *setting = (int)number;
    return BRUCE_OK;
}

typedef enum {
    EXTMOD_GPS, EXTMOD_RADIO, EXTMOD_PORT, EXTMOD_I2C, EXTMOD_PINS,
} extmod_category_t;

typedef struct {
    const char *label;
    extmod_category_t category;
    int type;
} extmod_entry_t;

static const extmod_entry_t s_entries[] = {
    {"GPS (UART)", EXTMOD_GPS, 0},
    {"CC1101", EXTMOD_RADIO, BRUCE_EXTERNAL_CC1101},
    {"NRF24", EXTMOD_RADIO, BRUCE_EXTERNAL_NRF24},
    {"UART", EXTMOD_PORT, BRUCE_EXTERNAL_UART},
    {"SPI", EXTMOD_PORT, BRUCE_EXTERNAL_SPI},
    {"CH9329", EXTMOD_PORT, BRUCE_EXTERNAL_CH9329},
    {"I2C device", EXTMOD_I2C, BRUCE_EXTERNAL_I2C},
    {"XL9555 / PCA9555", EXTMOD_I2C, BRUCE_EXTERNAL_XL9555},
    {"AW9523B", EXTMOD_I2C, BRUCE_EXTERNAL_AW9523},
    {"Pins", EXTMOD_PINS, 0},
};

int extmod_app_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    enum { count = sizeof(s_entries) / sizeof(s_entries[0]) };
    bruce_dialog_choice_t choices[count] = {0};
    for (size_t i = 0; i < count; ++i) choices[i].label = s_entries[i].label;
    size_t selected = 0;
    while (dialog__choice("External Modules", NULL, choices, count, &selected) == BRUCE_OK) {
        const extmod_entry_t *entry = &s_entries[selected];
        switch (entry->category) {
            case EXTMOD_GPS: extmod_app__gps(); break;
            case EXTMOD_RADIO: extmod_app__radio(entry->type); break;
            case EXTMOD_PORT: extmod_app__port(entry->type, entry->label); break;
            case EXTMOD_I2C: extmod_app__i2c(entry->type, entry->label); break;
            case EXTMOD_PINS: extmod_app__pins(); break;
        }
    }
    return 0;
}
