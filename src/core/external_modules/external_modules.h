#pragma once

#include "cJSON.h"
#include "core_sdk/external_modules.h"

/* Registers saved external devices after storage and the board HAL are ready. */
void external_modules__init(void);

void external_modules__radio_init(void);

void external_modules__gps_init(void);
bool external_modules__radio_overlaps_gps(const bruce_gps_wiring_t *gps);

void external_modules__config_init(void);
cJSON *external_modules__config_get(const char *id); /* Caller owns the returned object. */
/* Takes ownership of profile. NULL removes the entry. */
bruce_result_t external_modules__config_set(const char *id, cJSON *profile);
bool external_modules__config_int(const cJSON *profile, const char *key, int *out);
cJSON *external_modules__config_gps(int rx, int tx, int baud);
cJSON *external_modules__config_radio(const char *type, int cs, int control);
