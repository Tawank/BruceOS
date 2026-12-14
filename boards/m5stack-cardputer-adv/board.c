/* M5Stack Cardputer ADV: what the HAL drives so far. Same display and wiring as the Cardputer; more devices
 * move here as their drivers join the HAL. */

#include "hal/drivers/audio/i2s.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/drivers/keypad/tca8418.h"
#include "hal/hal.h"
#include "hal/hal_i2c.h"
#include "hal/hal_spi.h"

/* The display's own bus. A frame goes in one transfer. */
static const hal_spi_master_config_t spi2_config = {
    .host = SPI2_HOST, .sck = 36, .mosi = 35, .miso = -1, .max_transfer = 135 * 240 * 2 + 8
};
HAL_DEVICE(spi2, .driver = &hal_spi_master_driver, .config = &spi2_config);

/* ST7789, 135x240. ST7789V2; it takes the S3's 80 MHz SPI clock. */
static const lcd_config_t display_config = {
    .pclk_hz = 80000000,
    .gap = {{52, 40}, {40, 53}, {53, 40}, {40, 52}},
};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(37)}, {"dc", HAL_SOC_PIN(34)}, {"reset", HAL_SOC_PIN_LOW(33)})
);

/* PWM-dimmed backlight. */
static const pwm_led_config_t backlight_config = {
    .timer = LEDC_TIMER_0, .channel = LEDC_CHANNEL_7, .freq_hz = 256, .resolution_bits = 13, .fade = true
};
HAL_DEVICE(
    backlight, .driver = &pwm_led_driver, .config = &backlight_config, HAL_PINS({"led", HAL_SOC_PIN(38)})
);

/* Internal I2C for the keyboard and ES8311. */
static const hal_i2c_master_config_t i2c0_config = {
    .port = 0, .sda = 8, .scl = 9, .pullup = true, .speed_hz = 400000,
};
HAL_DEVICE(i2c0, .driver = &hal_i2c_master_driver, .config = &i2c0_config);

/* Seven rows and eight columns, polled over I2C. */
static const tca8418_config_t keyboard_config = {.rows = 0x7F, .cols = 0xFF};
HAL_DEVICE(keyboard, .driver = &tca8418_driver, .bus = &i2c0, .address = 0x34, .config = &keyboard_config);

HAL_DEVICE(
    speaker, .driver = &es8311_audio_driver, .bus = &i2c0, .address = 0x18,
    HAL_PINS({"bclk", HAL_SOC_PIN(41)}, {"lrclk", HAL_SOC_PIN(43)}, {"data", HAL_SOC_PIN(42)}, {"data_in", HAL_SOC_PIN(46)})
);

HAL_BOARD("M5Stack Cardputer ADV", &spi2, &display, &backlight, &i2c0, &keyboard, &speaker);
