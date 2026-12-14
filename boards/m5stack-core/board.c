/* M5Stack Core (Basic, Gray, Go). No battery level: its IP5306 charger
 * has no gauge. */

#include "hal/drivers/audio/pwm_buzzer.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/drivers/sd/spi.h"
#include "hal/hal.h"
#include "hal/hal_spi.h"

/* The display and the SD card share it. A frame goes in one transfer. */
HAL_SPI_MASTER(
    spi2, .host = SPI2_HOST, .sck = 18, .mosi = 23, .miso = 19, .max_transfer = LCD_FRAME_TRANSFER(240, 320)
);

HAL_DEVICE(sd, .driver = &sd_spi_driver, .bus = &spi2, HAL_PINS({"cs", HAL_SOC_PIN_LOW(4)}));

/* ILI9341, 240x320. Its RAM is the panel's size: no gaps. */
static const lcd_config_t display_config = {.pclk_hz = 40000000};
HAL_DEVICE(
    display, .driver = &ili9341_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(14)}, {"dc", HAL_SOC_PIN(27)}, {"reset", HAL_SOC_PIN_LOW(33)})
);

PWM_LED_BACKLIGHT(32);

HAL_DEVICE(speaker, .driver = &pwm_buzzer_driver, HAL_PINS({"output", HAL_SOC_PIN(25)}));

/* The row under the screen, left to right. */
HAL_DEVICE(
    buttons, HAL_PINS({"select", HAL_SOC_PIN_LOW(39)}, {"a", HAL_SOC_PIN_LOW(38)}, {"b", HAL_SOC_PIN_LOW(37)})
);

HAL_BOARD("M5Stack Core (Basic, Gray, Go)", &spi2, &sd, &display, &backlight, &speaker, &buttons);
