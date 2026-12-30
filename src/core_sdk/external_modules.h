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

/** Returns the wiring saved under instance id, applied on the next boot. */
bool external_modules__gps_saved(const char *id, bruce_gps_wiring_t *out);

/** Checks for supported NMEA sentences at the chosen baud without saving.
 * @permission config
 * @return BRUCE_ERR_BUSY if the UART is in use, or BRUCE_ERR_TIMEOUT if no
 * supported sentence arrived during the test.
 */
bruce_result_t external_modules__gps_test(const bruce_gps_wiring_t *wiring);

/** Saves validated wiring under instance id. NULL removes the instance.
 * @permission config
 */
bruce_result_t external_modules__gps_save(const char *id, const bruce_gps_wiring_t *wiring);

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

/** Reads or saves a radio instance's chip and custom CS/control pins on the
 * board's external SPI bus. A NULL wiring pointer removes the instance.
 */
bool external_modules__radio_wiring_saved(const char *id, bruce_external_radio_t *out_radio,
                                          bruce_radio_wiring_t *out);
bruce_result_t external_modules__radio_wiring_save(const char *id, bruce_external_radio_t radio,
                                                   const bruce_radio_wiring_t *wiring);

/** Checks a registered radio instance. Reports whether the board itself defines it. */
bruce_result_t external_modules__radio_status(const char *id, bruce_external_radio_t radio,
                                              bool *out_builtin);

/** True when the board itself provides this radio (an onboard, non-configurable module). */
bool external_modules__radio_builtin(bruce_external_radio_t radio);

/** Reads the wiring of the board's built-in radio. False when there is none. */
bool external_modules__radio_builtin_wiring(bruce_external_radio_t radio, bruce_radio_wiring_t *out);

#define BRUCE_EXTERNAL_PIN_LABEL_SIZE 32

typedef struct {
    char label[BRUCE_EXTERNAL_PIN_LABEL_SIZE];
    const char *owner; /**< HAL device name, or NULL if unclaimed. */
} bruce_external_pin_info_t;

/** Lists distinct pins exposed by the board's wiring presets. */
size_t external_modules__pins(bruce_external_pin_info_t *out, size_t capacity);

typedef struct {
    int gpio;          /**< SoC GPIO number. */
    const char *owner; /**< Device holding the pin, "Reserved", or NULL when free. */
} bruce_external_gpio_t;

/** Lists selectable SoC GPIOs for a pin picker, lowest first. With output set,
 * only output-capable pins are listed. Returns the number written. */
size_t external_modules__gpio_list(bruce_external_gpio_t *out, size_t capacity, bool output);

#define BRUCE_EXTERNAL_ID_MAX 24

typedef struct {
    char id[BRUCE_EXTERNAL_ID_MAX];   /**< Opaque storage key of the saved instance. */
    char type[BRUCE_EXTERNAL_ID_MAX]; /**< Device kind, e.g. "gps", "uart", "cc1101". */
} bruce_external_instance_t;

/** Lists saved external-module instances. Returns the number written. */
size_t external_modules__instances(bruce_external_instance_t *out, size_t capacity);

/** Writes an unused instance id for a new device of the given type ("type", then
 * "type-2", ...). out must hold BRUCE_EXTERNAL_ID_MAX bytes. */
void external_modules__new_id(const char *type, char *out, size_t size);

/** An SPI bus an SPI device can be wired to: one defined by the board, or one
 * added as an extmod instance. Identified to the user by name; matched by pins. */
typedef struct {
    char name[BRUCE_EXTERNAL_ID_MAX]; /**< HAL device name, shown in the bus picker. */
    int sck;
    int mosi;
    int miso;        /**< -1: none. */
    bool from_board; /**< Defined in board.c (not removable) rather than by extmod. */
    bool software;   /**< Bit-banged on these pins; no hardware SPI host used. */
} bruce_external_spi_bus_t;

/** Lists the SPI buses an SPI device can pick: board buses first, then extmod ones.
 * Returns the number written. */
size_t external_modules__spi_buses(bruce_external_spi_bus_t *out, size_t capacity);

/** Reads or saves an extmod-defined SPI bus instance (its SCK/MOSI/MISO pins; a
 * hardware SPI host is assigned automatically unless `software` asks for a
 * bit-banged bus). A NULL wiring pointer removes the instance. Only
 * name/sck/mosi/miso/software of the wiring are used. */
bool external_modules__spi_bus_saved(const char *id, bruce_external_spi_bus_t *out);
bruce_result_t external_modules__spi_bus_save(const char *id, const bruce_external_spi_bus_t *wiring);

/** An external I2S speaker (output): its clock, word-select and data pins. */
typedef struct {
    int bclk;
    int lrclk;
    int data;
} bruce_external_speaker_t;

/** An external PDM microphone (input): its clock and data pins. */
typedef struct {
    int clock;
    int data;
} bruce_external_microphone_t;

/** Reads or saves an extmod I2S speaker instance. NULL wiring removes it. The
 * device registers on the next boot and then appears among audio__outputs(). */
bool external_modules__speaker_saved(const char *id, bruce_external_speaker_t *out);
bruce_result_t external_modules__speaker_save(const char *id, const bruce_external_speaker_t *wiring);

/** Reads or saves an extmod PDM microphone instance. NULL wiring removes it. The
 * device registers on the next boot and then appears among audio__inputs(). */
bool external_modules__microphone_saved(const char *id, bruce_external_microphone_t *out);
bruce_result_t external_modules__microphone_save(const char *id, const bruce_external_microphone_t *wiring);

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

/** Returns the wiring saved under instance id for the next boot. */
bool external_modules__port_saved(const char *id, bruce_external_port_t type,
                                  bruce_external_port_wiring_t *out);

/** Saves wiring under instance id for the next boot. NULL removes the instance.
 * Requires config permission. */
bruce_result_t external_modules__port_save(const char *id, bruce_external_port_t type,
                                           const bruce_external_port_wiring_t *wiring);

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
bool external_modules__i2c_saved(const char *id, bruce_external_i2c_t type, bruce_external_i2c_wiring_t *out);

/** Saves an address under instance id for next boot, or removes the instance if wiring is NULL.
 * Requires config permission. */
bruce_result_t external_modules__i2c_save(const char *id, bruce_external_i2c_t type,
                                          const bruce_external_i2c_wiring_t *wiring);

/** Checks the active device and reads expander levels when out_levels is supplied.
 * Bit 0 represents P0.0, bit 8 represents P1.0. Requires config permission.
 */
bruce_result_t external_modules__i2c_status(bruce_external_i2c_t type, unsigned *out_levels);

/** An I2C bus an I2C device can be wired to: one defined by the board, or one
 * added as an extmod instance. Identified to the user by name; matched by pins. */
typedef struct {
    char name[BRUCE_EXTERNAL_ID_MAX]; /**< HAL device name, shown in the bus picker. */
    int sda;
    int scl;
    bool from_board; /**< Defined in board.c (not removable) rather than by extmod. */
    bool software;   /**< Bit-banged on these pins; no hardware I2C controller used. */
} bruce_external_i2c_bus_t;

/** Lists the I2C buses an I2C device can pick: board buses first, then extmod ones.
 * Returns the number written. */
size_t external_modules__i2c_buses(bruce_external_i2c_bus_t *out, size_t capacity);

/** Reads or saves an extmod-defined I2C bus instance (its SDA/SCL pins; a hardware
 * I2C controller is assigned automatically unless `software` asks for a bit-banged
 * bus). A NULL wiring pointer removes the instance. Only name/sda/scl/software of
 * the wiring are used. */
bool external_modules__i2c_bus_saved(const char *id, bruce_external_i2c_bus_t *out);
bruce_result_t external_modules__i2c_bus_save(const char *id, const bruce_external_i2c_bus_t *wiring);
