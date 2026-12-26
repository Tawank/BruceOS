#include "extmod_app.h"

#include <stdio.h>
#include <stdlib.h>

bruce_result_t extmod_app__choice(const char *title, const char *message,
                                  const bruce_dialog_choice_t *choices, size_t count, size_t *selected) {
    static const bruce_dialog_options_t options = {.style = BRUCE_DIALOG_STYLE_FULLSCREEN};
    return dialog__choice_ex(title, message, choices, count, selected, &options);
}

static void extmod_app__pins(void) {
    enum { capacity = 16 };
    struct {
        bruce_external_pin_info_t pins[capacity];
        bruce_dialog_choice_t choices[capacity + 1];
    } *view = calloc(1, sizeof(*view));
    if (view == NULL) return;
    size_t count = external_modules__pins(view->pins, capacity);
    if (count == 0) {
        dialog__message(BRUCE_DIALOG_INFO, "External pins", "No external pins are listed for this board.");
        free(view);
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        view->choices[i].label = view->pins[i].label;
        view->choices[i].right_text = view->pins[i].owner != NULL ? view->pins[i].owner : "Free";
    }
    view->choices[count].label = "Back";
    size_t selected = 0;
    (void)extmod_app__choice("External pins", NULL, view->choices, count + 1, &selected);
    free(view);
}

bruce_result_t extmod_app__number(const char *title, const char *range, int low, int high, int *setting) {
    char initial[16], value[16], *end;
    initial[0] = '\0';
    if (*setting >= low) snprintf(initial, sizeof(initial), "%d", *setting);
    bruce_result_t result = dialog__number_input(title, range, initial, value, sizeof(value));
    if (result != BRUCE_OK) return result;
    long number = strtol(value, &end, 10);
    if (end == value || *end != '\0' || number < low || number > high) return BRUCE_ERR_INVALID_ARGUMENT;
    *setting = (int)number;
    return BRUCE_OK;
}

bool extmod_app__edit(const char *title, const char *message, const extmod_field_t *fields, size_t count,
                      const char *confirm) {
    enum { max_fields = 6 };
    struct {
        bruce_dialog_choice_t rows[max_fields + 2];
        char values[max_fields][16];
    } *view;
    if (count > max_fields) return false;
    view = calloc(1, sizeof(*view));
    if (view == NULL) {
        dialog__message(BRUCE_DIALOG_ERROR, title, "Out of memory");
        return false;
    }

    bool confirmed = false;
    size_t selected = 0;
    for (;;) {
        bool complete = true;
        for (size_t i = 0; i < count; ++i) {
            const extmod_field_t *field = &fields[i];
            int value = field->value != NULL ? *field->value : field->fixed_value;
            if (field->value != NULL && value < field->min) {
                snprintf(view->values[i], sizeof(view->values[i]), "Choose");
                complete = false;
            } else {
                snprintf(view->values[i], sizeof(view->values[i]), "%d", value);
            }
            view->rows[i].label = field->label;
            view->rows[i].right_text = view->values[i];
        }
        size_t back = count;
        if (complete) view->rows[back++].label = confirm;
        view->rows[back].label = "Back";
        if (extmod_app__choice(title, message, view->rows, back + 1, &selected) != BRUCE_OK || selected == back)
            break;
        if (selected == count) {
            confirmed = true;
            break;
        }
        const extmod_field_t *field = &fields[selected];
        if (field->value == NULL) continue;
        bruce_result_t result = extmod_app__number(field->label, field->range, field->min, field->max, field->value);
        if (result == BRUCE_ERR_INVALID_ARGUMENT)
            dialog__message(BRUCE_DIALOG_ERROR, title, "Enter a whole number in the shown range.");
    }
    free(view);
    return confirmed;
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
    while (extmod_app__choice("External Modules", NULL, choices, count, &selected) == BRUCE_OK) {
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
