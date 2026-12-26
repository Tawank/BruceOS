/* M5Stack Cardputer: what the original and the ADV share, included by
 * boards/m5stack-cardputer/board.c and -adv/board.c, which add their own
 * keyboard and audio. */

#pragma once

#include "hal/drivers/battery/adc_battery.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/ir/rmt_ir.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/drivers/sd/spi.h"
#include "hal/hal.h"
#include "hal/hal_spi.h"
#include "hal/hal_uart.h"

/* The display's own bus. A frame goes in one transfer. */
HAL_SPI_MASTER(
    spi2, .host = SPI2_HOST, .sck = 36, .mosi = 35, .miso = -1, .max_transfer = LCD_FRAME_TRANSFER(135, 240)
);

/* ST7789V2, 135x240; it takes the S3's 80 MHz SPI clock. */
static const lcd_config_t display_config = {.pclk_hz = 80000000, .gap = LCD_GAP_135X240};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(37)}, {"dc", HAL_SOC_PIN(34)}, {"reset", HAL_SOC_PIN_LOW(33)})
);
PWM_LED_BACKLIGHT(38);

/* The SD card's own bus. */
HAL_SPI_MASTER(spi3, .host = SPI3_HOST, .sck = 40, .mosi = 14, .miso = 39, .max_transfer = 4096);

HAL_DEVICE(sd, .driver = &sd_spi_driver, .bus = &spi3, HAL_PINS({"cs", HAL_SOC_PIN_LOW(12)}));
/* A transmitter only. */
HAL_DEVICE(ir, .driver = &rmt_ir_driver, HAL_PINS({"tx", HAL_SOC_PIN(44)}));
HAL_DEVICE(buttons, HAL_PINS({"select", HAL_SOC_PIN_LOW(0)}));
HAL_DEVICE(battery, .driver = &adc_battery_driver, HAL_PINS({"sense", HAL_SOC_PIN(10)}));

#define CARDPUTER_DEVICES &spi2, &display, &backlight, &spi3, &sd, &ir, &buttons, &battery

/* Bruce's SD-sniffer wiring uses the SD bus plus two Grove pins. */
#define CARDPUTER_RADIO_WIRING                                                                     \
    {.type = "spi-radio", .label = "SD sniffer SPI", .bus = &spi3,                                \
     HAL_PINS({"cs", HAL_SOC_PIN_LOW(1)}, {"control", HAL_SOC_PIN(2)})}

/* Both models expose G2 (yellow) and G1 (white) on the Grove connector. */
static const hal_uart_config_t cardputer_grove_uart = {.port = UART_NUM_1, .baud = 9600};
#define CARDPUTER_GROVE_UART_PRESET(kind)                                                        \
    {.type = kind, .label = "Grove UART", .config = &cardputer_grove_uart,                         \
     HAL_PINS({"rx", HAL_SOC_PIN(1)}, {"tx", HAL_SOC_PIN(2)})}

#define CARDPUTER_SD_SPI_PRESET                                                                 \
    {.type = "spi", .label = "SD sniffer SPI", .bus = &spi3,                                     \
     HAL_PINS({"cs", HAL_SOC_PIN_LOW(1)}, {"control", HAL_SOC_PIN(2)})}

#define CARDPUTER_GROVE_UART_WIRING \
    CARDPUTER_GROVE_UART_PRESET("gps"), CARDPUTER_GROVE_UART_PRESET("uart"), \
    CARDPUTER_GROVE_UART_PRESET("ch9329")
