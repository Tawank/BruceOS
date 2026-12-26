#pragma once

#include "cJSON.h"
#include "core_sdk/external_modules.h"

/* Registers saved external devices after storage and the board HAL are ready. */
void external_modules__init(void);

void external_modules__radio_init(void);
void external_modules__ports_init(void);
void external_modules__i2c_init(void);
bool external_modules__board_owns_gpio(int gpio);

void external_modules__gps_init(void);

void external_modules__config_init(void);
void external_modules__config_i2c_pins(int sda, int scl);
cJSON *external_modules__config_get(const char *id); /* Caller owns the returned object. */
/* Takes ownership of profile. NULL removes the entry. */
bruce_result_t external_modules__config_set(const char *id, cJSON *profile);
bool external_modules__config_int(const cJSON *profile, const char *key, int *out);
cJSON *external_modules__config_uart(const char *type, int rx, int tx, int baud);
cJSON *external_modules__config_radio(const char *type, int cs, int control);

/* Call with a validated SoC GPIO or -1. */
bool external_modules__gpio_blocked(int gpio);
