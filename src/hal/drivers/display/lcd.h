#pragma once

#include "hal/hal.h"

/* MIPI DBI LCD controllers through ESP-IDF's esp_lcd: the ST7789 and the
 * ILI9341. 16-bit color, colors inverted (what every board's panel needs).
 *
 * Pins: "cs" and "dc", and "reset" if wired (else a software reset). On
 * SPI the device sits on an SPI bus (hal_spi_master_driver) and is added
 * to its host; the bus's max_transfer should hold a whole frame
 * (width * height * 2 + 8) so a frame goes in one transfer. On an 8-bit
 * parallel (i80) bus, with no parent bus: pins "wr" and "d0".."d7" too. */
typedef struct {
    uint8_t x, y;
} lcd_gap_t;

/* A command for the panel, with up to 14 parameter bytes. */
typedef struct {
    uint8_t cmd;
    uint8_t len;
    uint8_t data[14];
} lcd_init_cmd_t;

typedef struct {
    uint32_t pclk_hz; /* SPI clock, or the i80 write clock. */
    /* i80 only: bytes in one transfer, a whole frame (width * height * 2 + 8). */
    uint32_t i80_max_transfer;
    /* Where a panel smaller than the controller's RAM sits in it, for
     * rotations 0-3 (TFT_eSPI's ST7789_Rotation.h has them per panel size). */
    lcd_gap_t gap[4];
    /* MADCTL's BGR bit: on for panels whose subpixels run blue-green-red. */
    bool bgr;
    /* Sent after the controller's standard init, before rotation: what a
     * particular panel needs beyond it, as its vendor's init sequence does. */
    const lcd_init_cmd_t *init;
    size_t init_count;
} lcd_config_t;

extern const hal_driver_t st7789_driver;
extern const hal_driver_t ili9341_driver;
