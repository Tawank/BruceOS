/* LilyGO T-Display S3: what the HAL drives so far. Wiring from the legacy
 * pins_arduino.h; more devices move here as their drivers join the HAL.
 * Everything else still comes from sdkconfig.defaults. */

#include "hal/drivers/display/lcd.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/hal.h"
#include "hal/hal_hog.h"

/* GPIO 15 high powers the battery-sense path and, on battery, keeps the
 * board on (legacy PIN_POWER_ON). Low powers it off. */
static const hal_hog_config_t power_hold_config = {.active = true};
HAL_DEVICE(
    power_hold, .driver = &hal_hog_driver, .config = &power_hold_config, HAL_PINS({"hold", HAL_SOC_PIN(15)})
);

/* ST7789, 170x320. On the 8-bit parallel (i80) bus, not SPI. */
static const lcd_config_t display_config = {
    .pclk_hz = 10000000,
    .i80_max_transfer = 170 * 320 * 2 + 8,
    .gap = {{35, 0}, {0, 35}, {35, 0}, {0, 35}},
};
HAL_DEVICE(
    display, .driver = &st7789_driver, .config = &display_config,
    HAL_PINS(
        {"cs", HAL_SOC_PIN_LOW(6)}, {"dc", HAL_SOC_PIN(7)}, {"reset", HAL_SOC_PIN_LOW(5)},
        {"wr", HAL_SOC_PIN(8)}, {"d0", HAL_SOC_PIN(39)}, {"d1", HAL_SOC_PIN(40)}, {"d2", HAL_SOC_PIN(41)},
        {"d3", HAL_SOC_PIN(42)}, {"d4", HAL_SOC_PIN(45)}, {"d5", HAL_SOC_PIN(46)}, {"d6", HAL_SOC_PIN(47)},
        {"d7", HAL_SOC_PIN(48)}
    )
);

/* PWM-dimmed backlight. */
static const pwm_led_config_t backlight_config = {
    .timer = LEDC_TIMER_0, .channel = LEDC_CHANNEL_7, .freq_hz = 256, .resolution_bits = 13, .fade = true
};
HAL_DEVICE(
    backlight, .driver = &pwm_led_driver, .config = &backlight_config, HAL_PINS({"led", HAL_SOC_PIN(38)})
);

HAL_BOARD("LilyGO T-Display S3", &power_hold, &display, &backlight);
