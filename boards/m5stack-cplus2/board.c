/* M5StickC Plus2: what the HAL drives so far. More devices move here as their drivers join the HAL. */

#include "hal/drivers/audio/pdm_mic.h"
#include "hal/drivers/audio/pwm_buzzer.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/hal.h"
#include "hal/hal_spi.h"

/* The display's own bus. A frame goes in one transfer. */
static const hal_spi_master_config_t spi2_config = {
    .host = SPI2_HOST, .sck = 13, .mosi = 15, .miso = -1, .max_transfer = 135 * 240 * 2 + 8
};
HAL_DEVICE(spi2, .driver = &hal_spi_master_driver, .config = &spi2_config);

/* ST7789, 135x240. */
static const lcd_config_t display_config = {
    .pclk_hz = 40000000,
    .gap = {{52, 40}, {40, 53}, {53, 40}, {40, 52}},
};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(5)}, {"dc", HAL_SOC_PIN(14)}, {"reset", HAL_SOC_PIN_LOW(12)})
);

/* PWM-dimmed backlight. */
static const pwm_led_config_t backlight_config = {
    .timer = LEDC_TIMER_0, .channel = LEDC_CHANNEL_7, .freq_hz = 256, .resolution_bits = 13, .fade = true
};
HAL_DEVICE(
    backlight, .driver = &pwm_led_driver, .config = &backlight_config, HAL_PINS({"led", HAL_SOC_PIN(27)})
);

HAL_DEVICE(speaker, .driver = &pwm_buzzer_driver, HAL_PINS({"output", HAL_SOC_PIN(2)}));

HAL_DEVICE(mic, .driver = &pdm_mic_driver, HAL_PINS({"clock", HAL_SOC_PIN(0)}, {"data", HAL_SOC_PIN(34)}));

HAL_BOARD("M5StickC Plus2", &spi2, &display, &backlight, &speaker, &mic);
