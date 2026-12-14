/* LilyGO T-Display S3. Wiring from the legacy pins_arduino.h, its version
 * without touch and MMC: those have other pins. */

#include "hal/drivers/battery/adc_battery.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/hal.h"
#include "hal/hal_hog.h"

/* GPIO 15 high powers the battery-sense path and, on battery, keeps the
 * board on (legacy PIN_POWER_ON). Low powers it off. */
HAL_HOG(power_hold, true, {"hold", HAL_SOC_PIN(15)});

/* ST7789, 170x320. On the 8-bit parallel (i80) bus, not SPI. */
static const lcd_config_t display_config = {
    .pclk_hz = 10000000,
    .i80_max_transfer = LCD_FRAME_TRANSFER(170, 320),
    .gap = LCD_GAP_170X320,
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

PWM_LED_BACKLIGHT(38);

HAL_DEVICE(battery, .driver = &adc_battery_driver, HAL_PINS({"sense", HAL_SOC_PIN(4)}));

/* The front button, and the two side ones. */
HAL_DEVICE(
    buttons, HAL_PINS({"select", HAL_SOC_PIN_LOW(16)}, {"a", HAL_SOC_PIN_LOW(0)}, {"b", HAL_SOC_PIN_LOW(14)})
);

HAL_BOARD("LilyGO T-Display S3", &power_hold, &display, &backlight, &battery, &buttons);
