/* M5StickC Plus1.1: what the HAL drives so far. More devices move here as their drivers join the HAL. */

#include "hal/drivers/audio/pwm_buzzer.h"
#include "hal/drivers/display/lcd.h"
#include "hal/hal.h"
#include "hal/hal_spi.h"

/* The display's own bus. A frame goes in one transfer. */
static const hal_spi_master_config_t spi2_config = {
    .host = SPI2_HOST, .sck = 13, .mosi = 15, .miso = -1, .max_transfer = 135 * 240 * 2 + 8
};
HAL_DEVICE(spi2, .driver = &hal_spi_master_driver, .config = &spi2_config);

/* ST7789, 135x240. No backlight pin: the PMIC keeps it lit. */
static const lcd_config_t display_config = {
    .pclk_hz = 40000000,
    .gap = {{52, 40}, {40, 53}, {53, 40}, {40, 52}},
};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(5)}, {"dc", HAL_SOC_PIN(23)}, {"reset", HAL_SOC_PIN_LOW(18)})
);

HAL_DEVICE(speaker, .driver = &pwm_buzzer_driver, HAL_PINS({"output", HAL_SOC_PIN(2)}));

HAL_BOARD("M5StickC Plus1.1", &spi2, &display, &speaker);
