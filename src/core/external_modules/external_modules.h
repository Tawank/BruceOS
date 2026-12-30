#pragma once

#include "cJSON.h"
#include "core_sdk/external_modules.h"

typedef struct hal_device hal_device_t;

/* Registers saved external devices after storage and the board HAL are ready. */
void external_modules__init(void);

void external_modules__radio_init(void);
void external_modules__spi_bus_init(void);
const hal_device_t *external_modules__spi_find_bus(int sck, int mosi, int miso);
const char *external_modules__spi_pin_owner(int gpio);

/* UART controller pool: reset at init, then each active UART-family device claims
 * a free controller (preferring `preferred`, the board port). Returns -1 if none. */
void external_modules__uart_pool_reset(void);
int external_modules__uart_claim(int preferred);
void external_modules__ports_init(void);
void external_modules__i2c_init(void);
void external_modules__i2c_bus_init(void);
const hal_device_t *external_modules__i2c_find_bus(int sda, int scl);
const char *external_modules__i2c_pin_owner(int gpio);
void external_modules__audio_init(void);
bool external_modules__board_owns_gpio(int gpio);

void external_modules__gps_init(void);

void external_modules__config_init(void);
void external_modules__config_i2c_pins(int sda, int scl);
cJSON *external_modules__config_get(const char *id); /* Caller owns the returned object. */
/* Takes ownership of profile. NULL removes the entry. */
bruce_result_t external_modules__config_set(const char *id, cJSON *profile);

#define BRUCE_EXTERNAL_ID_SIZE 24
/* Upper bound on saved instances we enumerate at boot (registration itself is
 * capped lower by the HAL's external-device limit). */
#define HAL_EXTERNAL_INSTANCES_MAX 16

typedef struct {
    char id[BRUCE_EXTERNAL_ID_SIZE];   /* Opaque storage key for the saved instance. */
    char type[BRUCE_EXTERNAL_ID_SIZE]; /* Device kind, e.g. "gps", "uart", "cc1101". */
} external_config_entry_t;

/* Lists saved instances, newest-stored last. Returns the number written. */
size_t external_modules__config_list(external_config_entry_t *out, size_t capacity);
/* Writes an unused instance id for a new device of the given type ("type",
 * then "type-2", ...). out must hold BRUCE_EXTERNAL_ID_SIZE bytes. */
void external_modules__config_new_id(const char *type, char *out, size_t size);
bool external_modules__config_int(const cJSON *profile, const char *key, int *out);
cJSON *external_modules__config_uart(const char *type, int rx, int tx, int baud);
cJSON *external_modules__config_radio(const char *type, int cs, int control, int sck, int mosi, int miso);

/* Call with a validated SoC GPIO or -1. */
bool external_modules__gpio_blocked(int gpio);
