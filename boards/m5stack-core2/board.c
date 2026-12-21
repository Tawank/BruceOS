/* M5Stack Core2. No physical buttons: the touch screen is the only input.
 * PMIC registers are M5Unified's, not checked on a board yet. */

#include "hal/drivers/audio/i2s.h"
#include "hal/drivers/audio/pdm_mic.h"
#include "hal/drivers/battery/axp_battery.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/pmic/axp192.h"
#include "hal/drivers/sd/spi.h"
#include "hal/drivers/touch/ft5x06.h"
#include "hal/hal.h"
#include "hal/hal_hog.h"
#include "hal/hal_i2c.h"
#include "hal/hal_spi.h"

/* The board's I2C bus: PMIC, touch and the rest. */
HAL_I2C_MASTER(i2c0, .port = 0, .sda = 21, .scl = 22, .pullup = true, .speed_hz = 400000);

/* LDO2 at 3.3 V feeds the LCD and SD logic and the backlight: on from boot,
 * never dimmed (M5Unified's AXP192_Class.cpp). */
static const axp192_config_t pmic_config = {.ldo2_mv = 3300};
HAL_DEVICE(pmic, .driver = &axp192_driver, .bus = &i2c0, .address = 0x34, .config = &pmic_config);
HAL_HOG(display_power, true, {"ldo2", HAL_PIN(pmic, AXP192_LDO2)});

/* The display and the SD card share it. A frame goes in one transfer. */
HAL_SPI_MASTER(
    spi2, .host = SPI2_HOST, .sck = 18, .mosi = 23, .miso = 38, .max_transfer = LCD_FRAME_TRANSFER(240, 320)
);

HAL_DEVICE(sd, .driver = &sd_spi_driver, .bus = &spi2, HAL_PINS({"cs", HAL_SOC_PIN_LOW(4)}));

/* ILI9341, 240x320. Its RAM is the panel's size: no gaps. No reset
 * line (a software reset). */
static const lcd_config_t display_config = {.pclk_hz = 40000000};
HAL_DEVICE(
    display, .driver = &ili9341_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(5)}, {"dc", HAL_SOC_PIN(15)})
);

HAL_DEVICE(
    speaker, .driver = &i2s_audio_driver,
    HAL_PINS({"bclk", HAL_SOC_PIN(12)}, {"lrclk", HAL_SOC_PIN(0)}, {"data", HAL_SOC_PIN(2)})
);

/* Clocked by the speaker's lrclk pin: only one of them runs at a time. */
HAL_DEVICE(mic, .driver = &pdm_mic_driver, HAL_PINS({"clock", HAL_SOC_PIN(0)}, {"data", HAL_SOC_PIN(34)}));

HAL_DEVICE(battery, .driver = &axp192_battery_driver, .bus = &i2c0, .address = 0x34);

/* FT6336, reporting in the panel's 240x320: turned to rotation 1, whatever the
 * display's rotation is. */
static const ft5x06_config_t touch_config = {
    .orientation = {.swap_xy = true, .mirror_x = true, .width = 240, .height = 320}
};
HAL_DEVICE(touch, .driver = &ft5x06_driver, .bus = &i2c0, .address = 0x38, .config = &touch_config);

/* Port A has its own I2C pins, separate from the onboard bus. */
static const hal_i2c_master_config_t port_a_i2c = {
    .port = 1, .sda = 32, .scl = 33, .pullup = true, .speed_hz = 100000,
};
static const hal_wiring_preset_t wiring[] = {
    {.type = "i2c", .label = "Port A I2C", .config = &port_a_i2c,
     HAL_PINS({"sda", HAL_SOC_PIN(32)}, {"scl", HAL_SOC_PIN(33)})},
};

HAL_BOARD_WITH_WIRING(
    "M5Stack Core2", wiring, &i2c0, &pmic, &display_power, &spi2, &sd, &display, &speaker, &mic, &battery, &touch
);
