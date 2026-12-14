/* M5Stack DinMeter. Display pins from M5GFX.cpp's board_M5DinMeter. */

#include "hal/drivers/audio/pwm_buzzer.h"
#include "hal/drivers/battery/adc_battery.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/encoder/quadrature.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/hal.h"
#include "hal/hal_spi.h"

/* The display's own bus. A frame goes in one transfer. */
HAL_SPI_MASTER(
    spi2, .host = SPI2_HOST, .sck = 6, .mosi = 5, .miso = -1, .max_transfer = LCD_FRAME_TRANSFER(135, 240)
);

/* ST7789, 135x240. */
static const lcd_config_t display_config = {.pclk_hz = 40000000, .gap = LCD_GAP_135X240};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(7)}, {"dc", HAL_SOC_PIN(4)}, {"reset", HAL_SOC_PIN_LOW(8)})
);

PWM_LED_BACKLIGHT(9);

HAL_DEVICE(speaker, .driver = &pwm_buzzer_driver, HAL_PINS({"output", HAL_SOC_PIN(3)}));

HAL_DEVICE(battery, .driver = &adc_battery_driver, HAL_PINS({"sense", HAL_SOC_PIN(10)}));

static const quadrature_config_t encoder_config = {.steps_per_detent = 4};
HAL_DEVICE(
    encoder, .driver = &quadrature_driver, .config = &encoder_config,
    HAL_PINS({"a", HAL_SOC_PIN(41)}, {"b", HAL_SOC_PIN(40)})
);

/* The encoder's push. */
HAL_DEVICE(buttons, HAL_PINS({"select", HAL_SOC_PIN_LOW(42)}));

HAL_BOARD("M5Stack DinMeter", &spi2, &display, &backlight, &speaker, &battery, &encoder, &buttons);
