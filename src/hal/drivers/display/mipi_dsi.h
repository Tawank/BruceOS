#pragma once

#include "hal/hal.h"

/* A MIPI-DSI video-mode panel (ESP32-P4): esp_lcd's DSI bus, a DBI channel
 * for the controller's commands and a DPI framebuffer the DSI host streams
 * from. Draws go into that framebuffer through the PPA, which also turns
 * them for rotations 1-3. 16-bit color.
 *
 * Pins: "reset" (optional, on any GPIO controller). The D-PHY's supply
 * (VDD_MIPI_DPHY, an esp_ldo device on the P4) must be on before start. */

/* A controller command, sent over DBI before the video stream starts. */
typedef struct {
    uint8_t cmd;
    uint8_t len;
    uint16_t delay_ms; /* Wait after it. */
    const uint8_t *data;
} mipi_dsi_init_cmd_t;

/* Init table entries: a command with its parameter bytes, and one without. */
#define MIPI_DSI_CMD(command, delay, ...)                                                         \
    {.cmd = (command), .delay_ms = (delay), .data = (const uint8_t[]){__VA_ARGS__},               \
     .len = sizeof((const uint8_t[]){__VA_ARGS__})}
#define MIPI_DSI_CMD0(command, delay) {.cmd = (command), .delay_ms = (delay)}

typedef struct {
    uint16_t width, height; /* The panel's own resolution, at rotation 0. */
    /* Pixels left black on every side, inside which the screen is drawn:
     * a panel with rounded corners shows all of a rectangle inset by at
     * least 0.3 x the corner radius. The screen is then width - 2 * margin
     * by height - 2 * margin (CONFIG_BRUCE_DISPLAY_WIDTH/HEIGHT). The same
     * on every side, so the same at every rotation. */
    uint16_t margin;
    uint8_t lanes;
    uint16_t lane_mbps;
    uint8_t dpi_clock_mhz;
    uint16_t hsync, hbp, hfp; /* Pixel clocks. */
    uint16_t vsync, vbp, vfp; /* Lines. */
    const mipi_dsi_init_cmd_t *init;
    size_t init_count;
    /* The controller's ID, read from id_len one-byte registers starting at
     * id_reg (most significant first) before init; 0: not checked. A
     * different panel needs a different init, so a mismatch fails start. */
    uint8_t id_reg;
    uint8_t id_len;
    uint16_t id;
} mipi_dsi_config_t;

extern const hal_driver_t mipi_dsi_driver;

/* A panel that dims itself (an AMOLED's brightness register, DCS 0x51), as
 * an LED-class device for its display: `.bus` is that mipi_dsi_driver
 * device. Kept across the display stopping and starting again. */
extern const hal_driver_t mipi_dsi_brightness_driver;
