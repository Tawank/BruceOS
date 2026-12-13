/* M5Stack Core (Basic, Gray, Go): what the HAL drives so far. More devices move here as their drivers join
 * the HAL. */

#include "hal/drivers/audio/pwm_buzzer.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/hal.h"
#include "hal/hal_spi.h"

/* The display and the SD card share it. A frame goes in one transfer. */
static const hal_spi_master_config_t spi2_config = {
    .host = SPI2_HOST, .sck = 18, .mosi = 23, .miso = 19, .max_transfer = 240 * 320 * 2 + 8
};
HAL_DEVICE(spi2, .driver = &hal_spi_master_driver, .config = &spi2_config);

/* No driver yet: core/storage sets it up on spi2. */
HAL_DEVICE(sd, .bus = &spi2, HAL_PINS({"cs", HAL_SOC_PIN_LOW(4)}));

/* ILI9341, 240x320. Its RAM is the panel's size: no gaps. */
static const lcd_config_t display_config = {
    .pclk_hz = 40000000,
    .gap = {{0, 0}, {0, 0}, {0, 0}, {0, 0}},
};
HAL_DEVICE(
    display, .driver = &ili9341_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(14)}, {"dc", HAL_SOC_PIN(27)}, {"reset", HAL_SOC_PIN_LOW(33)})
);

/* PWM-dimmed backlight. */
static const pwm_led_config_t backlight_config = {
    .timer = LEDC_TIMER_0, .channel = LEDC_CHANNEL_7, .freq_hz = 256, .resolution_bits = 13, .fade = true
};
HAL_DEVICE(
    backlight, .driver = &pwm_led_driver, .config = &backlight_config, HAL_PINS({"led", HAL_SOC_PIN(32)})
);

HAL_DEVICE(speaker, .driver = &pwm_buzzer_driver, HAL_PINS({"output", HAL_SOC_PIN(25)}));

HAL_BOARD("M5Stack Core (Basic, Gray, Go)", &spi2, &sd, &display, &backlight, &speaker);
