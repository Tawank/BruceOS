/* M5StickC Plus1.1. */

#include "hal/drivers/audio/pwm_buzzer.h"
#include "hal/drivers/battery/adc_battery.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/ir/rmt_ir.h"
#include "hal/hal.h"
#include "hal/hal_spi.h"

/* The display's own bus. A frame goes in one transfer. */
HAL_SPI_MASTER(
    spi2, .host = SPI2_HOST, .sck = 13, .mosi = 15, .miso = -1, .max_transfer = LCD_FRAME_TRANSFER(135, 240)
);

/* ST7789, 135x240. No backlight pin: the PMIC keeps it lit. */
static const lcd_config_t display_config = {.pclk_hz = 40000000, .gap = LCD_GAP_135X240};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(5)}, {"dc", HAL_SOC_PIN(23)}, {"reset", HAL_SOC_PIN_LOW(18)})
);

HAL_DEVICE(speaker, .driver = &pwm_buzzer_driver, HAL_PINS({"output", HAL_SOC_PIN(2)}));

/* As the Plus2's, which shares its battery sensing; the legacy BAT_PIN (10) has no ADC. */
HAL_DEVICE(battery, .driver = &adc_battery_driver, HAL_PINS({"sense", HAL_SOC_PIN(38)}));

/* The front M5 button, and the two side ones. */
HAL_DEVICE(
    buttons, HAL_PINS({"select", HAL_SOC_PIN_LOW(37)}, {"a", HAL_SOC_PIN_LOW(0)}, {"b", HAL_SOC_PIN_LOW(39)})
);

/* A transmitter only. */
HAL_DEVICE(ir, .driver = &rmt_ir_driver, HAL_PINS({"tx", HAL_SOC_PIN(9)}));

HAL_BOARD("M5StickC Plus1.1", &spi2, &display, &speaker, &battery, &buttons, &ir);
