/* LilyGO T-Embed (no CC1101): another board than the T-Embed CC1101, with
 * other pins. Wiring from the legacy pins_arduino.h, its plain T_EMBED
 * branch. The header's GPIO 43 and 44 serve the infrared, I2C or a radio
 * module, whichever is plugged in, so none of them is set up here. */

#include "hal/drivers/audio/i2s.h"
#include "hal/drivers/battery/adc_battery.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/encoder/quadrature.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/drivers/sd/spi.h"
#include "hal/hal.h"
#include "hal/hal_hog.h"
#include "hal/hal_spi.h"
#include "hal/hal_i2c.h"
#include "hal/hal_uart.h"
#include "sdkconfig.h"

/* GPIO 46 high latches the peripheral power rail on (legacy PIN_POWER_ON,
 * set first thing in interface.cpp). Left low the ESP32-S3 still boots off
 * USB, but the display and SD card stay unpowered. Low powers it off. */
HAL_HOG(power_hold, true, {"hold", HAL_SOC_PIN(46)});

/* The SD card's own bus; nothing else is on it on this board. */
HAL_SPI_MASTER(spi3, .host = SPI3_HOST, .sck = 40, .mosi = 41, .miso = 38, .max_transfer = 4096);

HAL_DEVICE(sd, .driver = &sd_spi_driver, .bus = &spi3, HAL_PINS({"cs", HAL_SOC_PIN_LOW(39)}));

/* The display's own bus. A frame goes in one transfer. */
HAL_SPI_MASTER(
    spi2, .host = SPI2_HOST, .sck = 12, .mosi = 11, .miso = -1, .max_transfer = LCD_FRAME_TRANSFER(170, 320)
);

/* ST7789, 170x320. Portrait wiring; the gaps are TFT_eSPI's for a 170-wide panel. */
static const lcd_config_t display_config = {.pclk_hz = 80000000, .gap = LCD_GAP_170X320};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(10)}, {"dc", HAL_SOC_PIN(13)}, {"reset", HAL_SOC_PIN_LOW(9)})
);

/* Its boost converter flickers near a full PWM duty cycle: 255 is 200 here,
 * leaving the converter enough off-time to stay in regulation. */
PWM_LED_BACKLIGHT(15, .max = 200);

HAL_DEVICE(
    speaker, .driver = &i2s_audio_driver,
    HAL_PINS({"bclk", HAL_SOC_PIN(7)}, {"lrclk", HAL_SOC_PIN(5)}, {"data", HAL_SOC_PIN(6)})
);

HAL_DEVICE(battery, .driver = &adc_battery_driver, HAL_PINS({"sense", HAL_SOC_PIN(4)}));

/* Two steps a detent, as the legacy RotaryDecoder had it. */
static const quadrature_config_t encoder_config = {.steps_per_detent = 2, .detents_per_turn = 24};
HAL_DEVICE(
    encoder, .driver = &quadrature_driver, .config = &encoder_config,
    HAL_PINS({"a", HAL_SOC_PIN(2)}, {"b", HAL_SOC_PIN(1)})
);

/* The encoder's push. */
HAL_DEVICE(buttons, HAL_PINS({"select", HAL_SOC_PIN_LOW(0)}));

/* The external header shares UART0's usual console pins. */
#if !CONFIG_ESP_CONSOLE_UART_DEFAULT && !CONFIG_ESP_CONSOLE_UART_CUSTOM
static const hal_uart_config_t header_gps = {.port = UART_NUM_1, .baud = 9600};
static const hal_i2c_master_config_t external_i2c = {
    .port = 0, .sda = 43, .scl = 44, .pullup = true, .speed_hz = 100000,
};
static const hal_wiring_preset_t wiring[] = {
    {.type = "i2c", .label = "External header I2C", .config = &external_i2c,
     HAL_PINS({"sda", HAL_SOC_PIN(43)}, {"scl", HAL_SOC_PIN(44)})},
    {.type = "gps", .label = "External header UART", .config = &header_gps,
     HAL_PINS({"rx", HAL_SOC_PIN(44)}, {"tx", HAL_SOC_PIN(43)})},
    {.type = "spi-radio", .label = "SD sniffer SPI", .bus = &spi3,
     HAL_PINS({"cs", HAL_SOC_PIN_LOW(44)}, {"control", HAL_SOC_PIN(43)})},
};
#define T_EMBED_BOARD(name, ...) HAL_BOARD_WITH_WIRING(name, wiring, __VA_ARGS__)
#else
#define T_EMBED_BOARD(name, ...) HAL_BOARD(name, __VA_ARGS__)
#endif

T_EMBED_BOARD(
    "LilyGO T-Embed", &power_hold, &spi3, &sd, &spi2, &display, &backlight, &speaker, &battery, &encoder,
    &buttons
);
