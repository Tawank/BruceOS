/* LilyGO T-Display (original TTGO): what the HAL drives so far. Wiring from
 * the legacy pins_arduino.h; more devices move here as their drivers join
 * the HAL. Everything else still comes from sdkconfig.defaults. */

#include "hal/drivers/display/lcd.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/hal.h"
#include "hal/hal_hog.h"
#include "hal/hal_spi.h"

/* GPIO 14 high switches on the battery-sense voltage divider (legacy
 * ADC_EN); without it the battery reads wrong. */
static const hal_hog_config_t power_hold_config = {.active = true};
HAL_DEVICE(
    power_hold, .driver = &hal_hog_driver, .config = &power_hold_config, HAL_PINS({"hold", HAL_SOC_PIN(14)})
);

/* The display's own bus. A frame goes in one transfer. */
static const hal_spi_master_config_t spi2_config = {
    .host = SPI2_HOST, .sck = 18, .mosi = 19, .miso = -1, .max_transfer = 135 * 240 * 2 + 8
};
HAL_DEVICE(spi2, .driver = &hal_spi_master_driver, .config = &spi2_config);

/* ST7789, 135x240. */
static const lcd_config_t display_config = {
    .pclk_hz = 40000000,
    .gap = {{52, 40}, {40, 53}, {53, 40}, {40, 52}},
};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(5)}, {"dc", HAL_SOC_PIN(16)}, {"reset", HAL_SOC_PIN_LOW(23)})
);

/* PWM-dimmed backlight. */
static const pwm_led_config_t backlight_config = {
    .timer = LEDC_TIMER_0, .channel = LEDC_CHANNEL_7, .freq_hz = 256, .resolution_bits = 13, .fade = true
};
HAL_DEVICE(
    backlight, .driver = &pwm_led_driver, .config = &backlight_config, HAL_PINS({"led", HAL_SOC_PIN(4)})
);

HAL_BOARD("LilyGO T-Display", &power_hold, &spi2, &display, &backlight);
