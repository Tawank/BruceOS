/* M5Stack CoreS3: what the HAL drives so far. More devices move here as their drivers join the HAL. */

#include "hal/drivers/display/lcd.h"
#include "hal/drivers/gpio/aw9523.h"
#include "hal/hal.h"
#include "hal/hal_i2c.h"
#include "hal/hal_rail.h"
#include "hal/hal_spi.h"

/* The board's I2C bus: PMIC, touch and the rest; Core's board_i2c__acquire(). */
static const hal_i2c_master_config_t i2c0_config = {
    .port = 0, .sda = 12, .scl = 11, .pullup = true, .speed_hz = 400000
};
HAL_DEVICE(i2c0, .driver = &hal_i2c_master_driver, .config = &i2c0_config);

/* Port 1 as before Bruce's HAL: P1.7 (the SY7088 boost's enable, M5Unified's
 * Power_Class.cpp) an output, low until the display starts; the rest of
 * port 1 inputs. Port 0 is left as it is. */
static const aw9523_config_t expander_config = {.mask = 0xFF00, .outputs = 1u << 15, .levels = 0};
HAL_DEVICE(expander, .driver = &aw9523_driver, .bus = &i2c0, .address = 0x58, .config = &expander_config);
/* The backlight: on/off only, with the display. */
HAL_RAIL(backlight_power, .enable = HAL_PIN(expander, 15));

/* The display and the SD card share it. A frame goes in one transfer. */
static const hal_spi_master_config_t spi2_config = {
    .host = SPI2_HOST, .sck = 36, .mosi = 37, .miso = 35, .max_transfer = 240 * 320 * 2 + 8
};
HAL_DEVICE(spi2, .driver = &hal_spi_master_driver, .config = &spi2_config);

/* No driver yet: core/storage sets it up on spi2. */
HAL_DEVICE(sd, .bus = &spi2, HAL_PINS({"cs", HAL_SOC_PIN_LOW(4)}));

/* ILI9341, 240x320. Its RAM is the panel's size: no gaps. No reset
 * line (a software reset). DC (35) is also the bus's MISO, as the board
 * wires it (and as before the HAL). */
static const lcd_config_t display_config = {
    .pclk_hz = 40000000,
    .gap = {{0, 0}, {0, 0}, {0, 0}, {0, 0}},
};
HAL_DEVICE(
    display, .driver = &ili9341_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(3)}, {"dc", HAL_SOC_PIN(35)}), HAL_RAILS(&backlight_power)
);

HAL_BOARD("M5Stack CoreS3", &i2c0, &expander, &backlight_power, &spi2, &sd, &display);
