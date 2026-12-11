/* LilyGO T-Display-P4 V1.0 with the 4.1" 568x1232 AMOLED (H0410S001AMT001-V0):
 * a Raydium RM69A10 on MIPI-DSI, dimmed by its own brightness register,
 * and a Goodix GT9895 touch panel. The rest is
 * boards/lilygo-t-display-p4-common. */

#include "../lilygo-t-display-p4-common/t_display_p4.h"
#include "hal/drivers/touch/gt9895.h"

/* RM69A10's init sequence, from LilyGO's cpp_bus_driver (chip/mipi/rm69a10.h):
 * the column and row window (0-567, 0-1231), tearing signal on and the
 * brightness at 0, which "backlight" then sets. */
static const mipi_dsi_init_cmd_t rm69a10_init[] = {
    MIPI_DSI_CMD(0xFE, 0, 0xFD),
    MIPI_DSI_CMD(0x80, 0, 0xFC),
    MIPI_DSI_CMD(0xFE, 0, 0x00),
    MIPI_DSI_CMD(0x2A, 0, 0x00, 0x00, 0x02, 0x37),
    MIPI_DSI_CMD(0x2B, 0, 0x00, 0x00, 0x04, 0xCF),
    MIPI_DSI_CMD(0x31, 0, 0x00, 0x03, 0x02, 0x34),
    MIPI_DSI_CMD(0x30, 0, 0x00, 0x00, 0x04, 0xCF),
    MIPI_DSI_CMD(0x12, 0, 0x00),
    MIPI_DSI_CMD(0x35, 0, 0x00),
    MIPI_DSI_CMD(0x51, 0, 0x00),
    MIPI_DSI_CMD0(0x11, 120),
    MIPI_DSI_CMD0(0x29, 0),
};

/* The glass's corners are rounded: the screen is drawn this far in on every
 * side so none of it is cut off (at least 0.3 x the corner radius; 16 covers
 * a radius up to 54). CONFIG_BRUCE_DISPLAY_WIDTH/HEIGHT in sdkconfig.defaults
 * are 568 and 1232 less twice this. Not measured yet on the panel. */
#define AMOLED_MARGIN 16

/* 2 lanes at 1 Gbps, 60 MHz pixel clock; timing from lilygo_device_driver. */
static const mipi_dsi_config_t display_config = {
    .width = 568,
    .height = 1232,
    .margin = AMOLED_MARGIN,
    .lanes = 2,
    .lane_mbps = 1000,
    .dpi_clock_mhz = 60,
    .hsync = 50,
    .hbp = 150,
    .hfp = 50,
    .vsync = 40,
    .vbp = 120,
    .vfp = 80,
    .init = rm69a10_init,
    .init_count = sizeof(rm69a10_init) / sizeof(rm69a10_init[0]),
    .id_reg = 0xA1,
    .id_len = 1,
    .id = 0x01,
};
HAL_DEVICE(
    display, .driver = &mipi_dsi_driver, .config = &display_config, HAL_PINS({"reset", HAL_PIN_LOW(xl9535, 2)})
);

/* An AMOLED has no backlight: the panel dims itself. */
HAL_DEVICE(backlight, .driver = &mipi_dsi_brightness_driver, .bus = &display);

/* Reports in a 1060x2400 range over the panel. */
static const gt9895_config_t touch_config = {
    .raw_width = 1060, .raw_height = 2400, .width = 568, .height = 1232, .margin = AMOLED_MARGIN
};
HAL_DEVICE(
    touch, .driver = &gt9895_driver, .bus = &i2c0, .address = 0x5D, .config = &touch_config,
    HAL_PINS({"reset", HAL_PIN_LOW(xl9535, 3)})
);

HAL_BOARD("LilyGO T-Display-P4 AMOLED", T_DISPLAY_P4_DEVICES, &display, &backlight, &touch);
