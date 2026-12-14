/* M5StickS3. No driver yet: ES8311 audio and the M5PM1 PMIC, so no sound
 * and no battery level. */

#include "hal/drivers/display/lcd.h"
#include "hal/drivers/ir/rmt_ir.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/hal.h"
#include "hal/hal_spi.h"

/* The display's own bus. A frame goes in one transfer. */
HAL_SPI_MASTER(
    spi2, .host = SPI2_HOST, .sck = 40, .mosi = 39, .miso = -1, .max_transfer = LCD_FRAME_TRANSFER(135, 240)
);

/* ST7789, 135x240. */
static const lcd_config_t display_config = {.pclk_hz = 40000000, .gap = LCD_GAP_135X240};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(41)}, {"dc", HAL_SOC_PIN(45)}, {"reset", HAL_SOC_PIN_LOW(21)})
);

PWM_LED_BACKLIGHT(38);

HAL_DEVICE(ir, .driver = &rmt_ir_driver, HAL_PINS({"tx", HAL_SOC_PIN(46)}, {"rx", HAL_SOC_PIN(42)}));

/* The front button, and the side one. */
HAL_DEVICE(buttons, HAL_PINS({"select", HAL_SOC_PIN_LOW(11)}, {"a", HAL_SOC_PIN_LOW(12)}));

HAL_BOARD("M5StickS3", &spi2, &display, &backlight, &ir, &buttons);
