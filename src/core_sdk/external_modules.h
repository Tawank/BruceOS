#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "core_sdk/result.h"

/** External UART GPS settings. Pin directions are from Bruce's perspective. */
typedef struct {
    int rx;
    int tx; /**< -1 for receive-only. */
    int baud;
} bruce_gps_wiring_t;

/** Board connector preset, or NULL when external GPS wiring is unavailable. */
const char *external_modules__gps_preset(bruce_gps_wiring_t *out);

/** Returns the saved wiring, which is applied on the next boot. */
bool external_modules__gps_saved(bruce_gps_wiring_t *out);

/** Checks for supported NMEA sentences at the chosen baud without saving.
 * @permission config
 * @return BRUCE_ERR_BUSY if the UART is in use, or BRUCE_ERR_TIMEOUT if no
 * supported sentence arrived during the test.
 */
bruce_result_t external_modules__gps_test(const bruce_gps_wiring_t *wiring);

/** Saves validated wiring. NULL disables the external receiver on next boot.
 * @permission config
 */
bruce_result_t external_modules__gps_save(const bruce_gps_wiring_t *wiring);

typedef enum {
    BRUCE_EXTERNAL_RADIO_DISABLED = -1,
    BRUCE_EXTERNAL_CC1101,
    BRUCE_EXTERNAL_NRF24,
} bruce_external_radio_t;

typedef struct {
    int sck, mosi, miso;
    int cs, control; /**< Control is GDO0 for CC1101 and CE for NRF24. */
} bruce_radio_wiring_t;

/** Board wiring for a radio on the SD card's SPI bus. */
const char *external_modules__radio_preset(bruce_radio_wiring_t *out);
bool external_modules__radio_saved(bruce_external_radio_t *out_radio, bool *out_swap);

/** Saves a profile for next boot. Swap exchanges the two control pins. */
bruce_result_t external_modules__radio_save(bruce_external_radio_t radio, bool swap);

/** Reads or saves custom CS and control pins on the board's external SPI bus.
 * A NULL wiring pointer disables the profile.
 */
bool external_modules__radio_wiring_saved(bruce_external_radio_t *out_radio, bruce_radio_wiring_t *out);
bruce_result_t external_modules__radio_wiring_save(bruce_external_radio_t radio, const bruce_radio_wiring_t *wiring);

/** Checks the registered radio. Reports whether the board itself defines it. */
bruce_result_t external_modules__radio_status(bruce_external_radio_t radio, bool *out_builtin);

#define BRUCE_EXTERNAL_PIN_LABEL_SIZE 32

typedef struct {
    char label[BRUCE_EXTERNAL_PIN_LABEL_SIZE];
    const char *owner; /**< HAL device name, or NULL if unclaimed. */
} bruce_external_pin_info_t;

/** Lists distinct pins exposed by the board's wiring presets. */
size_t external_modules__pins(bruce_external_pin_info_t *out, size_t capacity);

typedef enum {
    BRUCE_EXTERNAL_UART,
    BRUCE_EXTERNAL_SPI,
    BRUCE_EXTERNAL_CH9329,
} bruce_external_port_t;

typedef struct {
    int rx, tx, baud;             /**< UART and CH9329, from Bruce's perspective. */
    int sck, mosi, miso, cs;       /**< SPI. Bus pins come from board wiring. */
    int alternate_cs;            /**< Second board CS option, or -1. */
    int clock_khz, mode;           /**< SPI clock and mode (0–3). */
} bruce_external_port_wiring_t;

/** Board connector defaults. Returns NULL when there is no suitable preset. */
const char *external_modules__port_preset(bruce_external_port_t type, bruce_external_port_wiring_t *out);

/** Returns wiring selected for the next boot. */
bool external_modules__port_saved(bruce_external_port_t type, bruce_external_port_wiring_t *out);

/** Saves wiring for the next boot. NULL disables the profile. Requires config permission. */
bruce_result_t external_modules__port_save(bruce_external_port_t type, const bruce_external_port_wiring_t *wiring);

/** Checks the active HAL registration. For CH9329, also queries chip information over UART.
 * Requires config permission.
 */
bruce_result_t external_modules__port_status(bruce_external_port_t type);

typedef enum {
    BRUCE_EXTERNAL_I2C,
    BRUCE_EXTERNAL_XL9555,
    BRUCE_EXTERNAL_AW9523,
} bruce_external_i2c_t;

typedef struct {
    int sda, scl;
    int address; /**< 7-bit address. */
} bruce_external_i2c_wiring_t;

/** Board connector and default address. */
const char *external_modules__i2c_preset(bruce_external_i2c_t type, bruce_external_i2c_wiring_t *out);
bool external_modules__i2c_saved(bruce_external_i2c_t type, bruce_external_i2c_wiring_t *out);

/** Saves an address for next boot, or disables the profile if wiring is NULL. Requires config permission. */
bruce_result_t external_modules__i2c_save(bruce_external_i2c_t type, const bruce_external_i2c_wiring_t *wiring);

/** Checks the active device and reads expander levels when out_levels is supplied.
 * Bit 0 represents P0.0, bit 8 represents P1.0. Requires config permission.
 */
bruce_result_t external_modules__i2c_status(bruce_external_i2c_t type, unsigned *out_levels);
