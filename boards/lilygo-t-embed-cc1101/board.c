/* LilyGO T-Embed CC1101: what the HAL drives so far. Wiring from the legacy
 * pins_arduino.h (its T_EMBED_1101 branch); more devices move here as their
 * drivers join the HAL. Everything else still comes from sdkconfig.defaults. */

#include "hal/drivers/display/lcd.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/hal.h"
#include "hal/hal_hog.h"
#include "hal/hal_spi.h"

/* GPIO 15 high latches the peripheral power rail on (legacy PIN_POWER_ON,
 * "Power on CC1101 and LED", set first thing in interface.cpp; it feeds the
 * display and SD card too). Left low the ESP32-S3 still boots off USB, but
 * the display, SD card and radio stay unpowered. Low powers it off. */
static const hal_hog_config_t power_hold_config = {.active = true};
HAL_DEVICE(
    power_hold, .driver = &hal_hog_driver, .config = &power_hold_config, HAL_PINS({"hold", HAL_SOC_PIN(15)})
);

/* The display and the SD card share these wires (legacy TFT_* and SD pins),
 * so one host drives both. A frame goes in one transfer. */
static const hal_spi_master_config_t spi2_config = {
    .host = SPI2_HOST, .sck = 11, .mosi = 9, .miso = 10, .max_transfer = 170 * 320 * 2 + 8
};
HAL_DEVICE(spi2, .driver = &hal_spi_master_driver, .config = &spi2_config);

/* No driver yet: core/storage sets it up on spi2. */
HAL_DEVICE(sd, .bus = &spi2, HAL_PINS({"cs", HAL_SOC_PIN_LOW(13)}));

/* ST7789, 170x320. Reset (40) is also I2S LRCLK: it only pulses
 * when the panel starts, before audio drives the pin. */
static const lcd_config_t display_config = {
    .pclk_hz = 40000000,
    .gap = {{35, 0}, {0, 35}, {35, 0}, {0, 35}},
};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(41)}, {"dc", HAL_SOC_PIN(16)}, {"reset", HAL_SOC_PIN_LOW(40)})
);

/* Its boost converter flickers at a literal 100% duty cycle; the legacy
 * analogWrite() always capped out at 254 for exactly this reason. */
static const pwm_led_config_t backlight_config = {
    .timer = LEDC_TIMER_0,
    .channel = LEDC_CHANNEL_7,
    .freq_hz = 256,
    .resolution_bits = 13,
    .max = 254,
    .fade = true
};
HAL_DEVICE(
    backlight, .driver = &pwm_led_driver, .config = &backlight_config, HAL_PINS({"led", HAL_SOC_PIN(21)})
);

HAL_BOARD("LilyGO T-Embed CC1101", &power_hold, &spi2, &sd, &display, &backlight);
