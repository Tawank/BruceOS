#pragma once

#include "core_sdk/external_modules.h"
#include "core_sdk/dialog.h"

int extmod_app_main(int argc, char **argv);
void extmod_app__gps(void);
void extmod_app__radio(bruce_external_radio_t radio);
void extmod_app__port(bruce_external_port_t type, const char *title);
void extmod_app__i2c(bruce_external_i2c_t type, const char *title);
bruce_result_t extmod_app__number(const char *title, const char *range, int low, int high, int *setting);

bruce_result_t extmod_app__choice(const char *title, const char *message,
                                  const bruce_dialog_choice_t *choices, size_t count, size_t *selected);

typedef struct {
    const char *label;
    const char *range;
    int min, max;
    int *value; /* NULL for a read-only row. */
    int fixed_value;
} extmod_field_t;

bool extmod_app__edit(const char *title, const char *message, const extmod_field_t *fields, size_t count,
                      const char *confirm);
