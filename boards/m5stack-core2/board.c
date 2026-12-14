/* M5Stack Core2: what the HAL drives so far. More devices move here as their drivers join the HAL. */

#include "hal/drivers/audio/i2s.h"
#include "hal/drivers/audio/pdm_mic.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/pmic/axp192.h"
#include "hal/hal.h"
#include "hal/hal_hog.h"
#include "hal/hal_i2c.h"
#include "hal/hal_spi.h"

/* The board's I2C bus: PMIC, touch and the rest; Core's board_i2c__acquire(). */
static const hal_i2c_master_config_t i2c0_config = {
    .port = 0, .sda = 21, .scl = 22, .pullup = true, .speed_hz = 400000
};
HAL_DEVICE(i2c0, .driver = &hal_i2c_master_driver, .config = &i2c0_config);

/* LDO2 at 3.3 V feeds the LCD and SD logic and the backlight: on from boot,
 * never dimmed (M5Unified's AXP192_Class.cpp). The battery gauge is still
 * Core's (BRUCE_BATTERY_BACKEND_AXP192). */
static const axp192_config_t pmic_config = {.ldo2_mv = 3300};
HAL_DEVICE(pmic, .driver = &axp192_driver, .bus = &i2c0, .address = 0x34, .config = &pmic_config);
static const hal_hog_config_t display_power_config = {.active = true};
HAL_DEVICE(
    display_power, .driver = &hal_hog_driver, .config = &display_power_config,
    HAL_PINS({"ldo2", HAL_PIN(pmic, AXP192_LDO2)})
);

/* The display and the SD card share it. A frame goes in one transfer. */
static const hal_spi_master_config_t spi2_config = {
    .host = SPI2_HOST, .sck = 18, .mosi = 23, .miso = 38, .max_transfer = 240 * 320 * 2 + 8
};
HAL_DEVICE(spi2, .driver = &hal_spi_master_driver, .config = &spi2_config);

/* No driver yet: core/storage sets it up on spi2. */
HAL_DEVICE(sd, .bus = &spi2, HAL_PINS({"cs", HAL_SOC_PIN_LOW(4)}));

/* ILI9341, 240x320. Its RAM is the panel's size: no gaps. No reset
 * line (a software reset). */
static const lcd_config_t display_config = {
    .pclk_hz = 40000000,
    .gap = {{0, 0}, {0, 0}, {0, 0}, {0, 0}},
};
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

HAL_BOARD("M5Stack Core2", &i2c0, &pmic, &display_power, &spi2, &sd, &display, &speaker, &mic);
