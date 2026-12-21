/* M5Stack CoreS3. No physical buttons: the touch screen is the only input.
 * PMIC and expander registers are M5Unified's, not checked on a board yet.
 * No driver yet: AW88298 speaker amplifier, ES7210 microphones, camera. */

#include "hal/drivers/battery/axp_battery.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/gpio/aw9523.h"
#include "hal/drivers/sd/spi.h"
#include "hal/drivers/touch/ft5x06.h"
#include "hal/hal.h"
#include "hal/hal_i2c.h"
#include "hal/hal_rail.h"
#include "hal/hal_spi.h"
#include "hal/hal_uart.h"

/* The board's I2C bus: PMIC, touch and the rest. */
HAL_I2C_MASTER(i2c0, .port = 0, .sda = 12, .scl = 11, .pullup = true, .speed_hz = 400000);

/* Port 1 as before Bruce's HAL: P1.7 (the SY7088 boost's enable, M5Unified's
 * Power_Class.cpp) an output, low until the display starts; the rest of
 * port 1 inputs. Port 0 is left as it is. */
static const aw9523_config_t expander_config = {.mask = 0xFF00, .outputs = 1u << 15, .levels = 0};
HAL_DEVICE(expander, .driver = &aw9523_driver, .bus = &i2c0, .address = 0x58, .config = &expander_config);
/* The backlight: on/off only, with the display. */
HAL_RAIL(backlight_power, .enable = HAL_PIN(expander, 15));

/* The display and the SD card share it. A frame goes in one transfer. */
HAL_SPI_MASTER(
    spi2, .host = SPI2_HOST, .sck = 36, .mosi = 37, .miso = 35, .max_transfer = LCD_FRAME_TRANSFER(240, 320)
);

HAL_DEVICE(sd, .driver = &sd_spi_driver, .bus = &spi2, HAL_PINS({"cs", HAL_SOC_PIN_LOW(4)}));

/* ILI9341, 240x320. Its RAM is the panel's size: no gaps. No reset
 * line (a software reset). DC (35) is also the bus's MISO, as the board
 * wires it (and as before the HAL). */
static const lcd_config_t display_config = {.pclk_hz = 40000000};
HAL_DEVICE(
    display, .driver = &ili9341_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(3)}, {"dc", HAL_SOC_PIN(35)}), HAL_RAILS(&backlight_power)
);

HAL_DEVICE(battery, .driver = &axp2101_battery_driver, .bus = &i2c0, .address = 0x34);

/* FT6336, reporting in the panel's 240x320: turned to rotation 1, whatever the
 * display's rotation is. */
static const ft5x06_config_t touch_config = {
    .orientation = {.swap_xy = true, .mirror_x = true, .width = 240, .height = 320}
};
HAL_DEVICE(touch, .driver = &ft5x06_driver, .bus = &i2c0, .address = 0x38, .config = &touch_config);

/* Port A has its own I2C pins, separate from the onboard bus. */
static const hal_i2c_master_config_t port_a_i2c = {
    .port = 1, .sda = 2, .scl = 1, .pullup = true, .speed_hz = 100000,
};
static const hal_uart_config_t port_c_uart = {.port = UART_NUM_1, .baud = 9600};
static const hal_wiring_preset_t wiring[] = {
    {.type = "i2c", .label = "Port A I2C", .config = &port_a_i2c,
     HAL_PINS({"sda", HAL_SOC_PIN(2)}, {"scl", HAL_SOC_PIN(1)})},
    {.type = "gps", .label = "Port C UART", .config = &port_c_uart,
     HAL_PINS({"rx", HAL_SOC_PIN(18)}, {"tx", HAL_SOC_PIN(17)})},
};

HAL_BOARD_WITH_WIRING("M5Stack CoreS3", wiring, &i2c0, &expander, &backlight_power, &spi2, &sd, &display, &battery, &touch);
