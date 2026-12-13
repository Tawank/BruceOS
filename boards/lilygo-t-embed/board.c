/* LilyGO T-Embed (no CC1101): what the HAL drives so far. Wiring from the
 * legacy pins_arduino.h (its plain T_EMBED branch); more devices move here
 * as their drivers join the HAL. The encoder, button and ADC battery still
 * come from sdkconfig.defaults. */

#include "hal/drivers/audio/i2s.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/hal.h"
#include "hal/hal_hog.h"
#include "hal/hal_spi.h"

/* GPIO 46 high latches the peripheral power rail on (legacy PIN_POWER_ON,
 * set first thing in interface.cpp). Left low the ESP32-S3 still boots off
 * USB, but the display and SD card stay unpowered. Low powers it off. */
static const hal_hog_config_t power_hold_config = {.active = true};
HAL_DEVICE(
    power_hold, .driver = &hal_hog_driver, .config = &power_hold_config, HAL_PINS({"hold", HAL_SOC_PIN(46)})
);

/* The SD card's own bus; nothing else is on it on this board. Transfers up
 * to 4096 bytes, as core/storage set it up before. */
static const hal_spi_master_config_t spi3_config = {
    .host = SPI3_HOST, .sck = 40, .mosi = 41, .miso = 38, .max_transfer = 4096
};
HAL_DEVICE(spi3, .driver = &hal_spi_master_driver, .config = &spi3_config);

/* No driver yet: core/storage sets it up on spi3. */
HAL_DEVICE(sd, .bus = &spi3, HAL_PINS({"cs", HAL_SOC_PIN_LOW(39)}));

/* The display's own bus. A frame goes in one transfer. */
static const hal_spi_master_config_t spi2_config = {
    .host = SPI2_HOST, .sck = 12, .mosi = 11, .miso = -1, .max_transfer = 170 * 320 * 2 + 8
};
HAL_DEVICE(spi2, .driver = &hal_spi_master_driver, .config = &spi2_config);

/* ST7789, 170x320. Portrait wiring; the gaps are TFT_eSPI's for a 170-wide panel. */
static const lcd_config_t display_config = {
    .pclk_hz = 80000000,
    .gap = {{35, 0}, {0, 35}, {35, 0}, {0, 35}},
};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(10)}, {"dc", HAL_SOC_PIN(13)}, {"reset", HAL_SOC_PIN_LOW(9)})
);

/* Its boost converter flickers near a full PWM duty cycle: 255 is 200 here,
 * leaving the converter enough off-time to stay in regulation. */
static const pwm_led_config_t backlight_config = {
    .timer = LEDC_TIMER_0,
    .channel = LEDC_CHANNEL_7,
    .freq_hz = 256,
    .resolution_bits = 13,
    .max = 200,
    .fade = true
};
HAL_DEVICE(
    backlight, .driver = &pwm_led_driver, .config = &backlight_config, HAL_PINS({"led", HAL_SOC_PIN(15)})
);

HAL_DEVICE(
    speaker, .driver = &i2s_audio_driver,
    HAL_PINS({"bclk", HAL_SOC_PIN(7)}, {"lrclk", HAL_SOC_PIN(5)}, {"data", HAL_SOC_PIN(6)})
);

HAL_BOARD("LilyGO T-Embed", &power_hold, &spi3, &sd, &spi2, &display, &backlight, &speaker);
