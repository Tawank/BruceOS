/* XK404: what the HAL drives so far. More devices move here as their drivers join the HAL. */

#include "hal/drivers/audio/pwm_buzzer.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/hal.h"
#include "hal/hal_spi.h"

/* The display and the SD card share it. A frame goes in one transfer. */
static const hal_spi_master_config_t spi2_config = {
    .host = SPI2_HOST, .sck = 17, .mosi = 18, .miso = 8, .max_transfer = 240 * 280 * 2 + 8
};
HAL_DEVICE(spi2, .driver = &hal_spi_master_driver, .config = &spi2_config);

/* No driver yet: core/storage sets it up on spi2. */
HAL_DEVICE(sd, .bus = &spi2, HAL_PINS({"cs", HAL_SOC_PIN_LOW(3)}));

/* ST7789, 240x280. */
static const lcd_config_t display_config = {
    .pclk_hz = 40000000,
    .gap = {{0, 0}, {0, 0}, {0, 0}, {0, 0}},
};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(7)}, {"dc", HAL_SOC_PIN(15)}, {"reset", HAL_SOC_PIN_LOW(16)})
);

/* PWM-dimmed backlight. */
static const pwm_led_config_t backlight_config = {
    .timer = LEDC_TIMER_0, .channel = LEDC_CHANNEL_7, .freq_hz = 256, .resolution_bits = 13, .fade = true
};
HAL_DEVICE(
    backlight, .driver = &pwm_led_driver, .config = &backlight_config, HAL_PINS({"led", HAL_SOC_PIN(6)})
);

HAL_DEVICE(speaker, .driver = &pwm_buzzer_driver, HAL_PINS({"output", HAL_SOC_PIN(40)}));

HAL_BOARD("XK404", &spi2, &sd, &display, &backlight, &speaker);
