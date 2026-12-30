#pragma once

#include "core_sdk/dialog.h"
#include "core_sdk/external_modules.h"

int extmod_app_main(int argc, char **argv);

/* ---- Shared dialog helpers ------------------------------------------------ */

bruce_result_t extmod_app__choice(
    const char *title, const char *message, const bruce_dialog_choice_t *choices, size_t count,
    size_t *selected
);
bruce_result_t extmod_app__number(const char *title, const char *range, int low, int high, int *setting);

/* Pin picker: lists valid SoC GPIOs annotated with their owner. Returns true and
 * writes the chosen GPIO to *gpio; false on cancel. `output` restricts to
 * output-capable pins; `optional` adds a "None" row that selects -1. */
bool extmod_app__pick_pin(const char *title, bool output, bool optional, int *gpio);

/* ---- Connection-first editor ---------------------------------------------- */

typedef enum {
    EXTMOD_FIELD_PIN,      /* input-capable GPIO; opens the pin picker */
    EXTMOD_FIELD_PIN_OUT,  /* output-capable GPIO; opens the pin picker */
    EXTMOD_FIELD_NUMBER,   /* opens the number input */
    EXTMOD_FIELD_ENUM,     /* opens a chooser over options; stores the index */
    EXTMOD_FIELD_READONLY, /* shown but never editable */
} extmod_field_kind_t;

typedef struct {
    const char *label;
    const char *range; /* hint shown while editing a number field */
    int min, max;      /* number bounds */
    bool optional;     /* a pin field may be None (-1) */
    extmod_field_kind_t kind;
    int *value;                 /* pins: GPIO or -1; numbers: value; enums: index */
    const char *const *options; /* EXTMOD_FIELD_ENUM: option labels */
    size_t option_count;
} extmod_field_t;

typedef enum {
    EXTMOD_ACTION_BACK,
    EXTMOD_ACTION_SAVE,
    EXTMOD_ACTION_TEST,
    EXTMOD_ACTION_PRESET,
    EXTMOD_ACTION_DELETE,
    EXTMOD_ACTION_MODULE, /* the "Module" row: caller reselects the chip */
    EXTMOD_ACTION_BUS,    /* the "SPI bus" row: caller reselects the bus */
} extmod_action_t;

typedef struct {
    const char *title;
    const char *message;
    extmod_field_t *fields;
    size_t field_count;
    bool read_only;           /* internal device: fields fixed, only Test + Back */
    bool allow_preset;        /* show "Wiring presets" */
    bool allow_test;          /* show "Test profile" */
    bool allow_delete;        /* show "Remove" (an existing saved instance) */
    const char *module_label; /* non-NULL: show a "Module" row with this value, returns MODULE */
    const char *bus_label;    /* non-NULL: show a bus row with this value, returns BUS */
    const char *bus_row;      /* bus row label; NULL means "SPI bus" */
} extmod_editor_t;

/* Runs the connection-first editor until a terminal action is chosen. Field
 * edits are handled in place; Save/Test/Presets/Remove/Back return to the caller. */
extmod_action_t extmod_app__editor(const extmod_editor_t *editor);

/* ---- Instance list (one category) ----------------------------------------- */

typedef struct {
    const char *label; /* chip name shown to the user, e.g. "CC1101" */
    const char *type;  /* backend type string, e.g. "cc1101" */
} extmod_chip_t;

/* Fills a short right-hand summary for a saved instance. Return false to omit. */
typedef bool (*extmod_summary_fn)(const char *id, const char *type, char *out, size_t size);

/* A board-provided (built-in) module, shown read-only in the same list. */
typedef struct {
    const char *label;  /* chip name, e.g. "CC1101" */
    const char *detail; /* right-hand text, e.g. "Built-in" */
} extmod_builtin_t;

typedef enum { EXTMOD_PICK_BACK, EXTMOD_PICK_EDIT, EXTMOD_PICK_ADD, EXTMOD_PICK_BUILTIN } extmod_pick_t;

/* Lists built-in modules (read-only), then saved instances whose type matches one
 * of `chips`, then a single "Add module" row (omitted when chip_count is 0).
 * Writes the chosen instance id (EDIT) or the built-in index (BUILTIN, via out_index). */
extmod_pick_t extmod_app__instance_list(
    const char *title, const extmod_chip_t *chips, size_t chip_count, extmod_summary_fn summary,
    const extmod_builtin_t *builtins, size_t builtin_count, char *out_id, size_t id_size, size_t *out_index
);

/* ---- Per-category flows --------------------------------------------------- */

void extmod_app__gps(void);
void extmod_app__radio(bruce_external_radio_t radio, const char *title);
void extmod_app__port(bruce_external_port_t type, const char *title);
void extmod_app__i2c(const char *title, const extmod_chip_t *chips, size_t chip_count);
/* Speaker (input=false) or microphone (input=true), via the audio HAL. */
void extmod_app__audio(bool input, const char *title);
void extmod_app__spi_bus(void);
void extmod_app__i2c_bus(void);
void extmod_app__placeholder(const char *title, const char *detail);

/* SPI bus picker: lists registered buses (board + extmod); writes the chosen bus's
 * SCK, MOSI and MISO pins to the three out params. Returns false on cancel. */
bool extmod_app__pick_spi_bus(const char *title, int *sck, int *mosi, int *miso);

/* Name of the registered SPI bus wired to these pins, or "Choose" when none matches. */
void extmod_app__spi_bus_name(int sck, int mosi, int miso, char *out, size_t size);

/* I2C bus picker: lists registered buses (board + extmod); writes the chosen bus's
 * SDA and SCL pins to the two out params. Returns false on cancel. */
bool extmod_app__pick_i2c_bus(const char *title, int *sda, int *scl);

/* Name of the registered I2C bus wired to these pins, or "Choose" when none matches. */
void extmod_app__i2c_bus_name(int sda, int scl, char *out, size_t size);
