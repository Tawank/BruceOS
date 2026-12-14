/* XK404. No battery level: its BQ25896 charger has no gauge. */

#include "hal/drivers/audio/pwm_buzzer.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/ir/rmt_ir.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/drivers/sd/spi.h"
#include "hal/hal.h"
#include "hal/hal_spi.h"

/* The display and the SD card share it. A frame goes in one transfer. */
HAL_SPI_MASTER(
    spi2, .host = SPI2_HOST, .sck = 17, .mosi = 18, .miso = 8, .max_transfer = LCD_FRAME_TRANSFER(240, 280)
);

HAL_DEVICE(sd, .driver = &sd_spi_driver, .bus = &spi2, HAL_PINS({"cs", HAL_SOC_PIN_LOW(3)}));

/* ST7789, 240x280. */
static const lcd_config_t display_config = {.pclk_hz = 40000000};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(7)}, {"dc", HAL_SOC_PIN(15)}, {"reset", HAL_SOC_PIN_LOW(16)})
);

PWM_LED_BACKLIGHT(6);

HAL_DEVICE(speaker, .driver = &pwm_buzzer_driver, HAL_PINS({"output", HAL_SOC_PIN(40)}));

HAL_DEVICE(ir, .driver = &rmt_ir_driver, HAL_PINS({"tx", HAL_SOC_PIN(2)}, {"rx", HAL_SOC_PIN(1)}));

/* OK, up, down, right, left. */
HAL_DEVICE(
    buttons, HAL_PINS(
                 {"select", HAL_SOC_PIN_LOW(0)}, {"a", HAL_SOC_PIN_LOW(39)}, {"b", HAL_SOC_PIN_LOW(38)},
                 {"c", HAL_SOC_PIN_LOW(11)}, {"d", HAL_SOC_PIN_LOW(10)}
             )
);

HAL_BOARD("XK404", &spi2, &sd, &display, &backlight, &speaker, &ir, &buttons);
