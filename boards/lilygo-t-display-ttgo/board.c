/* LilyGO T-Display (original TTGO). Wiring from the legacy pins_arduino.h. */

#include "hal/drivers/battery/adc_battery.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/hal.h"
#include "hal/hal_hog.h"
#include "hal/hal_spi.h"

/* GPIO 14 high switches on the battery-sense voltage divider (legacy
 * ADC_EN); without it the battery reads wrong. */
HAL_HOG(power_hold, true, {"hold", HAL_SOC_PIN(14)});

/* The display's own bus. A frame goes in one transfer. */
HAL_SPI_MASTER(
    spi2, .host = SPI2_HOST, .sck = 18, .mosi = 19, .miso = -1, .max_transfer = LCD_FRAME_TRANSFER(135, 240)
);

/* ST7789, 135x240. */
static const lcd_config_t display_config = {.pclk_hz = 40000000, .gap = LCD_GAP_135X240};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(5)}, {"dc", HAL_SOC_PIN(16)}, {"reset", HAL_SOC_PIN_LOW(23)})
);

PWM_LED_BACKLIGHT(4);

HAL_DEVICE(battery, .driver = &adc_battery_driver, HAL_PINS({"sense", HAL_SOC_PIN(34)}));

HAL_DEVICE(buttons, HAL_PINS({"select", HAL_SOC_PIN_LOW(0)}, {"a", HAL_SOC_PIN_LOW(35)}));

HAL_BOARD("LilyGO T-Display", &power_hold, &spi2, &display, &backlight, &battery, &buttons);
