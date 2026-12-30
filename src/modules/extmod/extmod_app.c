#include "extmod_app.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bruce_result_t extmod_app__choice(
    const char *title, const char *message, const bruce_dialog_choice_t *choices, size_t count,
    size_t *selected
) {
    static const bruce_dialog_options_t options = {.style = BRUCE_DIALOG_STYLE_FULLSCREEN};
    return dialog__choice_ex(title, message, choices, count, selected, &options);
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

bool extmod_app__pick_pin(const char *title, bool output, bool optional, int *gpio) {
    enum { capacity = 56 };
    struct {
        bruce_external_gpio_t pins[capacity];
        char labels[capacity][16];
        bruce_dialog_choice_t choices[capacity + 2];
    } *view = calloc(1, sizeof(*view));
    if (view == NULL) return false;
    size_t count = external_modules__gpio_list(view->pins, capacity, output);
    size_t rows = 0, first = 0, none_row = SIZE_MAX, selected = 0;
    if (optional) {
        view->choices[rows].label = "None";
        view->choices[rows].right_text = "Disconnected";
        if (*gpio < 0) selected = rows;
        none_row = rows++;
    }
    first = rows;
    for (size_t i = 0; i < count; ++i) {
        snprintf(view->labels[i], sizeof(view->labels[i]), "GPIO %d", view->pins[i].gpio);
        view->choices[rows].label = view->labels[i];
        view->choices[rows].right_text = view->pins[i].owner != NULL ? view->pins[i].owner : "Free";
        /* In use by another device or reserved: shown greyed, not pickable. The
         * field's own current pin stays selectable so it can be re-chosen. */
        view->choices[rows].disabled = view->pins[i].owner != NULL && view->pins[i].gpio != *gpio;
        if (view->pins[i].gpio == *gpio) selected = rows;
        ++rows;
    }
    size_t back = rows;
    view->choices[rows++].label = "Back";
    bool chosen = false;
    while (!chosen) {
        if (extmod_app__choice(title, "Select a GPIO", view->choices, rows, &selected) != BRUCE_OK ||
            selected == back)
            break;
        if (optional && selected == none_row) {
            *gpio = -1;
            chosen = true;
        } else if (view->choices[selected].disabled) {
            const bruce_external_gpio_t *pin = &view->pins[selected - first];
            char busy[48];
            snprintf(busy, sizeof(busy), "GPIO %d is in use by %s.", pin->gpio, pin->owner);
            dialog__message(BRUCE_DIALOG_INFO, title, busy);
        } else {
            *gpio = view->pins[selected - first].gpio;
            chosen = true;
        }
    }
    free(view);
    return chosen;
}

static void extmod_app__format(const extmod_field_t *field, char *out, size_t size) {
    int value = field->value != NULL ? *field->value : field->min;
    switch (field->kind) {
        case EXTMOD_FIELD_ENUM:
            snprintf(
                out,
                size,
                "%s",
                value >= 0 && (size_t)value < field->option_count ? field->options[value] : "?"
            );
            return;
        case EXTMOD_FIELD_PIN:
        case EXTMOD_FIELD_PIN_OUT:
        case EXTMOD_FIELD_READONLY: /* every read-only field in this app is a board GPIO */
            if (value < 0) snprintf(out, size, "%s", field->optional ? "None" : "Choose");
            else snprintf(out, size, "GPIO %d", value);
            return;
        default: snprintf(out, size, "%d", value); return;
    }
}

static void extmod_app__edit_field(const extmod_editor_t *editor, const extmod_field_t *field) {
    if (field->kind == EXTMOD_FIELD_NUMBER) {
        bruce_result_t result =
            extmod_app__number(field->label, field->range, field->min, field->max, field->value);
        if (result == BRUCE_ERR_INVALID_ARGUMENT)
            dialog__message(BRUCE_DIALOG_ERROR, editor->title, "Enter a whole number in the shown range.");
    } else if (field->kind == EXTMOD_FIELD_ENUM) {
        bruce_dialog_choice_t options[8] = {0};
        size_t count = field->option_count < 8 ? field->option_count : 8;
        for (size_t i = 0; i < count; ++i) options[i].label = field->options[i];
        size_t selected = *field->value >= 0 && (size_t)*field->value < count ? (size_t)*field->value : 0;
        if (extmod_app__choice(field->label, NULL, options, count, &selected) == BRUCE_OK)
            *field->value = (int)selected;
    } else {
        extmod_app__pick_pin(
            field->label, field->kind == EXTMOD_FIELD_PIN_OUT, field->optional, field->value
        );
    }
}

void extmod_app__spi_bus_name(int sck, int mosi, int miso, char *out, size_t size) {
    bruce_external_spi_bus_t buses[8];
    size_t count = external_modules__spi_buses(buses, 8);
    for (size_t i = 0; i < count; ++i)
        if (buses[i].sck == sck && buses[i].mosi == mosi && buses[i].miso == miso) {
            snprintf(out, size, "%s", buses[i].name);
            return;
        }
    snprintf(out, size, "Choose");
}

bool extmod_app__pick_spi_bus(const char *title, int *sck, int *mosi, int *miso) {
    enum { capacity = 8 };
    struct {
        bruce_external_spi_bus_t buses[capacity];
        char rights[capacity][20];
        bruce_dialog_choice_t choices[capacity + 1];
    } *view = calloc(1, sizeof(*view));
    if (view == NULL) return false;
    size_t count = external_modules__spi_buses(view->buses, capacity);
    size_t selected = 0;
    for (size_t i = 0; i < count; ++i) {
        snprintf(
            view->rights[i],
            sizeof(view->rights[i]),
            "%d/%d/%d%s",
            view->buses[i].sck,
            view->buses[i].mosi,
            view->buses[i].miso,
            view->buses[i].software ? " soft" : ""
        );
        view->choices[i].label = view->buses[i].name;
        view->choices[i].right_text = view->rights[i];
        view->choices[i].icon_name = view->buses[i].from_board ? "lan" : "expansion-card";
        if (view->buses[i].sck == *sck && view->buses[i].mosi == *mosi && view->buses[i].miso == *miso)
            selected = i;
    }
    bool chosen = false;
    if (count == 0) {
        dialog__message(BRUCE_DIALOG_INFO, title, "No SPI bus. Add one under 'SPI bus' first.");
    } else {
        size_t back = count;
        view->choices[count].label = "Back";
        if (extmod_app__choice(title, "SCK/MOSI/MISO", view->choices, count + 1, &selected) == BRUCE_OK &&
            selected != back) {
            *sck = view->buses[selected].sck;
            *mosi = view->buses[selected].mosi;
            *miso = view->buses[selected].miso;
            chosen = true;
        }
    }
    free(view);
    return chosen;
}

extmod_action_t extmod_app__editor(const extmod_editor_t *editor) {
    enum { max_fields = 10, max_rows = max_fields + 7 };
    if (editor->field_count > max_fields) return EXTMOD_ACTION_BACK;
    bruce_dialog_choice_t rows[max_rows];
    char values[max_fields][20];
    size_t selected = 0;
    for (;;) {
        memset(rows, 0, sizeof(rows));
        size_t n = 0;
        for (size_t i = 0; i < editor->field_count; ++i) {
            extmod_app__format(&editor->fields[i], values[i], sizeof(values[i]));
            rows[n].label = editor->fields[i].label;
            rows[n].right_text = values[i];
            /* In an editable screen, a read-only row (e.g. the SPI bus's own
             * SCK/MOSI/MISO) is greyed to show it is set by the bus, not here. */
            rows[n].disabled = !editor->read_only && editor->fields[i].kind == EXTMOD_FIELD_READONLY;
            ++n;
        }
        size_t module = SIZE_MAX, bus = SIZE_MAX, preset = SIZE_MAX, test = SIZE_MAX, save = SIZE_MAX,
               remove = SIZE_MAX;
        if (!editor->read_only && editor->module_label != NULL) {
            rows[n].label = "Module";
            rows[n].right_text = editor->module_label;
            module = n++;
        }
        if (!editor->read_only && editor->bus_label != NULL) {
            rows[n].label = editor->bus_row != NULL ? editor->bus_row : "SPI bus";
            rows[n].right_text = editor->bus_label;
            bus = n++;
        }
        if (!editor->read_only && editor->allow_preset) {
            rows[n].label = "Wiring presets";
            preset = n++;
        }
        if (editor->allow_test) {
            rows[n].label = "Test profile";
            test = n++;
        }
        if (!editor->read_only) {
            rows[n].label = "Save";
            save = n++;
        }
        if (!editor->read_only && editor->allow_delete) {
            rows[n].label = "Remove";
            remove = n++;
        }
        size_t back = n;
        rows[n++].label = "Back";

        if (extmod_app__choice(editor->title, editor->message, rows, n, &selected) != BRUCE_OK ||
            selected == back)
            return EXTMOD_ACTION_BACK;
        if (selected == module) return EXTMOD_ACTION_MODULE;
        if (selected == bus) return EXTMOD_ACTION_BUS;
        if (selected == preset) return EXTMOD_ACTION_PRESET;
        if (selected == test) return EXTMOD_ACTION_TEST;
        if (selected == save) return EXTMOD_ACTION_SAVE;
        if (selected == remove) return EXTMOD_ACTION_DELETE;
        if (selected < editor->field_count) {
            const extmod_field_t *field = &editor->fields[selected];
            if (!editor->read_only && field->kind != EXTMOD_FIELD_READONLY && field->value != NULL)
                extmod_app__edit_field(editor, field);
        }
    }
}

extmod_pick_t extmod_app__instance_list(
    const char *title, const extmod_chip_t *chips, size_t chip_count, extmod_summary_fn summary,
    const extmod_builtin_t *builtins, size_t builtin_count, char *out_id, size_t id_size, size_t *out_index
) {
    enum { max_rows = 20 };
    struct {
        bruce_external_instance_t inst[16];
        char labels[max_rows][28];
        char rights[max_rows][28];
        bruce_dialog_choice_t choices[max_rows + 2];
        /* >=0: saved-instance index; -1: Add row; <=-2: -(builtin index) - 2. */
        int ref[max_rows];
    } *view = calloc(1, sizeof(*view));
    if (view == NULL) return EXTMOD_PICK_BACK;
    size_t rows = 0;
    for (size_t b = 0; b < builtin_count && rows < max_rows; ++b) {
        view->choices[rows].label = builtins[b].label;
        view->choices[rows].right_text = builtins[b].detail != NULL ? builtins[b].detail : "Built-in";
        view->ref[rows] = -(int)b - 2;
        ++rows;
    }
    size_t ninst = external_modules__instances(view->inst, 16);
    for (size_t i = 0; i < ninst && rows < max_rows; ++i) {
        const char *label = NULL;
        for (size_t c = 0; c < chip_count; ++c)
            if (strcmp(view->inst[i].type, chips[c].type) == 0) label = chips[c].label;
        if (label == NULL) continue;
        snprintf(view->labels[rows], sizeof(view->labels[rows]), "%s", label);
        if (summary == NULL || !summary(view->inst[i].id, view->inst[i].type, view->rights[rows], 28))
            snprintf(view->rights[rows], 28, "%s", view->inst[i].id);
        view->choices[rows].label = view->labels[rows];
        view->choices[rows].right_text = view->rights[rows];
        view->ref[rows] = (int)i;
        ++rows;
    }
    size_t add = SIZE_MAX;
    if (chip_count > 0 && rows < max_rows) {
        view->choices[rows].label = "Add module";
        view->choices[rows].icon_name = "plus";
        view->ref[rows] = -1;
        add = rows++;
    }
    size_t back = rows;
    view->choices[rows++].label = "Back";
    size_t selected = 0;
    extmod_pick_t result = EXTMOD_PICK_BACK;
    if (extmod_app__choice(title, NULL, view->choices, rows, &selected) == BRUCE_OK && selected != back) {
        int ref = view->ref[selected];
        if (selected == add) {
            result = EXTMOD_PICK_ADD;
        } else if (ref <= -2) {
            if (out_index != NULL) *out_index = (size_t)(-ref - 2);
            result = EXTMOD_PICK_BUILTIN;
        } else {
            snprintf(out_id, id_size, "%s", view->inst[ref].id);
            result = EXTMOD_PICK_EDIT;
        }
    }
    free(view);
    return result;
}

void extmod_app__placeholder(const char *title, const char *detail) {
    dialog__message(BRUCE_DIALOG_INFO, title, detail);
}

/* Read-only overview of every selectable GPIO and what claims it. */
static void extmod_app__pins(void) {
    enum { capacity = 56 };
    struct {
        bruce_external_gpio_t pins[capacity];
        char labels[capacity][16];
        bruce_dialog_choice_t choices[capacity + 1];
    } *view = calloc(1, sizeof(*view));
    if (view == NULL) return;
    size_t count = external_modules__gpio_list(view->pins, capacity, false);
    for (size_t i = 0; i < count; ++i) {
        snprintf(view->labels[i], sizeof(view->labels[i]), "GPIO %d", view->pins[i].gpio);
        view->choices[i].label = view->labels[i];
        view->choices[i].right_text = view->pins[i].owner != NULL ? view->pins[i].owner : "Free";
    }
    view->choices[count].label = "Back";
    for (;;) {
        size_t selected = 0;
        if (extmod_app__choice("Available pins", NULL, view->choices, count + 1, &selected) != BRUCE_OK ||
            selected == count)
            break;
    }
    free(view);
}

typedef enum {
    CAT_GPS,
    CAT_RADIO,
    CAT_PORT,
    CAT_I2C,
    CAT_AUDIO,
    CAT_SPIBUS,
    CAT_I2CBUS,
    CAT_PLACEHOLDER,
    CAT_PINS
} extmod_cat_kind_t;

typedef struct {
    const char *label;
    const char *icon;
    extmod_cat_kind_t kind;
    int subtype; /* radio or port enum for a single-chip category */
    const extmod_chip_t *chips;
    size_t chip_count;
    const char *detail; /* placeholder text */
} extmod_menu_t;

static const extmod_chip_t s_rf[] = {
    {"CC1101", "cc1101"}
};
static const extmod_chip_t s_nrf24[] = {
    {"NRF24", "nrf24"}
};
static const extmod_chip_t s_hid[] = {
    {"CH9329", "ch9329"}
};
static const extmod_chip_t s_uart[] = {
    {"UART", "uart"}
};
static const extmod_chip_t s_spi[] = {
    {"SPI device", "spi"}
};
static const extmod_chip_t s_i2c[] = {
    {"I2C device", "i2c"}
};
static const extmod_chip_t s_expander[] = {
    {"XL9555 / PCA9555", "xl9555"},
    {"AW9523B",          "aw9523"}
};

static const extmod_menu_t s_menu[] = {
    {"RF",            "antenna",          CAT_RADIO,       BRUCE_EXTERNAL_CC1101, s_rf,       1, NULL                                             },
    {"GPS",           "crosshairs-gps",   CAT_GPS,         0,                     NULL,       0, NULL                                             },
    {"HID",           "keyboard",         CAT_PORT,        BRUCE_EXTERNAL_CH9329, s_hid,      1, NULL                                             },
    {"NRF24",         "radio-handheld",   CAT_RADIO,       BRUCE_EXTERNAL_NRF24,  s_nrf24,    1, NULL                                             },
    {"SD card",       "sd",               CAT_PLACEHOLDER, 0,                     NULL,       0, "SD card modules are not configurable here yet." },
    {"Ethernet",      "ethernet",         CAT_PLACEHOLDER, 0,                     NULL,       0, "Ethernet modules are not configurable here yet."},
    {"Speaker",       "volume-high",      CAT_AUDIO,       0,                     NULL,       0, NULL                                             },
    {"Microphone",    "microphone",       CAT_AUDIO,       1,                     NULL,       0, NULL                                             },
    {"GPIO expander", "expansion-card",   CAT_I2C,         0,                     s_expander, 2, NULL                                             },
    {"UART",          "arrow-left-right", CAT_PORT,        BRUCE_EXTERNAL_UART,   s_uart,     1, NULL                                             },
    {"SPI device",    "expansion-card",   CAT_PORT,        BRUCE_EXTERNAL_SPI,    s_spi,      1, NULL                                             },
    {"SPI bus",       "lan",              CAT_SPIBUS,      0,                     NULL,       0, NULL                                             },
    {"I2C device",    "expansion-card",   CAT_I2C,         0,                     s_i2c,      1, NULL                                             },
    {"I2C bus",       "ip-network",       CAT_I2CBUS,      0,                     NULL,       0, NULL                                             },
    {"Pins",          "lan-connect",      CAT_PINS,        0,                     NULL,       0, NULL                                             },
};

static void extmod_app__open(const extmod_menu_t *entry) {
    switch (entry->kind) {
        case CAT_GPS: extmod_app__gps(); break;
        case CAT_RADIO: extmod_app__radio((bruce_external_radio_t)entry->subtype, entry->label); break;
        case CAT_PORT: extmod_app__port((bruce_external_port_t)entry->subtype, entry->label); break;
        case CAT_I2C: extmod_app__i2c(entry->label, entry->chips, entry->chip_count); break;
        case CAT_AUDIO: extmod_app__audio(entry->subtype != 0, entry->label); break;
        case CAT_SPIBUS: extmod_app__spi_bus(); break;
        case CAT_I2CBUS: extmod_app__i2c_bus(); break;
        case CAT_PLACEHOLDER: extmod_app__placeholder(entry->label, entry->detail); break;
        case CAT_PINS: extmod_app__pins(); break;
    }
}

int extmod_app_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    enum { count = sizeof(s_menu) / sizeof(s_menu[0]) };
    bruce_dialog_choice_t choices[count + 1] = {0};
    for (size_t i = 0; i < count; ++i) {
        choices[i].label = s_menu[i].label;
        choices[i].icon_name = s_menu[i].icon;
    }
    choices[count].label = "Back";
    size_t selected = 0;
    while (extmod_app__choice("External Modules", NULL, choices, count + 1, &selected) == BRUCE_OK) {
        if (selected == count) break;
        extmod_app__open(&s_menu[selected]);
    }
    return 0;
}
