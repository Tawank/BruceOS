/* LilyGO T-Display-P4 V1.0: what both panel versions share, included by
 * boards/lilygo-t-display-p4-tft/board.c and -amoled/board.c, which add
 * their own display, touch and brightness.
 *
 * Wiring from LilyGO's lilygo_device_driver (src/device/t_display_p4/v1/
 * config.h) and the V1.0 schematics; bring-up order from its driver.cpp.
 * Not yet in the HAL: PCF8563 RTC, AW86224 haptics,
 * SGM38121 camera supply, IP101 Ethernet and the keyboard expansion. */

#pragma once

#include "hal/drivers/audio/i2s.h"
#include "hal/drivers/battery/bq27220.h"
#include "hal/drivers/coprocessor/hosted.h"
#include "hal/drivers/display/mipi_dsi.h"
#include "hal/drivers/gpio/xl9555.h"
#include "hal/drivers/imu/icm20948.h"
#include "hal/drivers/power/esp_ldo.h"
#include "hal/drivers/rf/sx1262.h"
#include "hal/hal.h"
#include "hal/hal_hog.h"
#include "hal/hal_i2c.h"
#include "hal/hal_rail.h"
#include "hal/hal_spi.h"

/* On-chip LDOs, on from boot as LilyGO's InitPower() has them: VO3 at
 * 2.5 V feeds the MIPI D-PHY, VO4 at 3.3 V the pins the SD card is on. */
static const esp_ldo_config_t dphy_power_config = {.channel = 3, .voltage_mv = 2500};
HAL_DEVICE(dphy_power, .driver = &esp_ldo_driver, .config = &dphy_power_config);
static const esp_ldo_config_t io_power_config = {.channel = 4, .voltage_mv = 3300};
HAL_DEVICE(io_power, .driver = &esp_ldo_driver, .config = &io_power_config);

/* The LoRa radio's chip select off the SPI bus from boot, until its driver
 * takes it. GPIO 24 is also USB Serial/JTAG's D-, unused on this board. */
static const hal_hog_config_t spi2_quiet_config = {.active = false};
HAL_DEVICE(
    spi2_quiet, .driver = &hal_hog_driver, .config = &spi2_quiet_config, HAL_PINS({"lora-cs", HAL_SOC_PIN_LOW(24)})
);

/* XL9535, BQ27220, PCF8563 and the touch controller. */
static const hal_i2c_master_config_t i2c0_config = {
    .port = 0, .sda = 7, .scl = 8, .pullup = true, .speed_hz = 400000
};
HAL_DEVICE(i2c0, .driver = &hal_i2c_master_driver, .config = &i2c0_config);

/* ES8311, AW86224, SGM38121, ICM20948 and the camera. */
static const hal_i2c_master_config_t i2c1_config = {
    .port = 1, .sda = 20, .scl = 21, .pullup = true, .speed_hz = 400000
};
HAL_DEVICE(i2c1, .driver = &hal_i2c_master_driver, .config = &i2c1_config);

/* XL9535 (the XL9555's registers). Pins 0-7 are its IO0-IO7, 8-15 its
 * IO10-IO17:
 *   0 3.3 V enable, low on: must stay on, or chips reset oddly and the P4
 *     can stick in download mode (LilyGO)
 *   1 SKY13453 antenna switch: high internal antenna, low the MMCX1 jack
 *   2 display reset, 3 touch reset (low)
 *   4 touch INT, 7 ICM20948 INT, 10 PCF8563 INT, 11 C6 wake-up, 15 radio
 *     DIO1: inputs
 *   5 Ethernet reset (low), 6 audio power (high on), 8 USB PHY power (high
 *     on: off costs about 20 mA), 9 GPS wake-up, 12 C6 enable (high runs),
 *   13 SD card power (low on), 14 radio reset (low)
 * At boot: internal antenna, audio and USB PHY on, the SD card powered;
 * the display, touch, radio, C6 and Ethernet held in reset until used. */
static const xl9555_config_t xl9535_config = {
    .levels = (1u << 1) | (1u << 6) | (1u << 8),
    .inputs = (1u << 4) | (1u << 7) | (1u << 10) | (1u << 11) | (1u << 15),
};
HAL_DEVICE(xl9535, .driver = &xl9555_driver, .bus = &i2c0, .address = 0x20, .config = &xl9535_config);

HAL_DEVICE(battery, .driver = &bq27220_driver, .bus = &i2c0, .address = 0x55);

/* ES8311 DAC and NS4150B amplifier. */
HAL_DEVICE(
    speaker, .driver = &es8311_audio_driver, .bus = &i2c1, .address = 0x18,
    HAL_PINS({"bclk", HAL_SOC_PIN(12)}, {"lrclk", HAL_SOC_PIN(9)},
             {"data", HAL_SOC_PIN(10)}, {"mclk", HAL_SOC_PIN(13)})
);
HAL_DEVICE(imu, .driver = &icm20948_driver, .bus = &i2c1, .address = 0x68);

/* LoRa (CS 24) and the keyboard expansion's radios. */
static const hal_spi_master_config_t spi2_config = {
    .host = SPI2_HOST, .sck = 2, .mosi = 3, .miso = 4, .max_transfer = 4096
};
HAL_DEVICE(spi2, .driver = &hal_spi_master_driver, .config = &spi2_config);

/* XL9535 IO15 powers the card, active low. */
HAL_RAIL(sd_power, .enable = HAL_PIN_LOW(xl9535, 13), .on_delay_ms = 10);

#if CONFIG_BRUCE_SD_NATIVE
HAL_DEVICE(sd, HAL_RAILS(&sd_power),
    HAL_PINS({"clk", HAL_SOC_PIN(43)}, {"cmd", HAL_SOC_PIN(44)}, {"d0", HAL_SOC_PIN(39)},
             {"d1", HAL_SOC_PIN(40)}, {"d2", HAL_SOC_PIN(41)}, {"d3", HAL_SOC_PIN(42)}));
#define T_DISPLAY_P4_SD_DEVICES &sd
#else
static const hal_spi_master_config_t spi3_config = {
    .host = SPI3_HOST, .sck = 43, .mosi = 44, .miso = 39, .max_transfer = 4096
};
HAL_DEVICE(spi3, .driver = &hal_spi_master_driver, .config = &spi3_config);

HAL_DEVICE(sd, .bus = &spi3, HAL_PINS({"cs", HAL_SOC_PIN_LOW(42)}), HAL_RAILS(&sd_power));
#define T_DISPLAY_P4_SD_DEVICES &spi3, &sd
#endif

/* SX1262: RadioLib's defaults, as LilyGO's examples begin() it: a 1.6 V
 * TCXO on DIO3 and the antenna switch on DIO2. An LR2021 can sit here
 * instead; it isn't answered for. */
static const sx1262_config_t lora_config = {.tcxo_code = 0x00, .tcxo_delay_us = 5000, .dio2_rf_switch = true};
HAL_DEVICE(
    lora, .driver = &sx1262_driver, .bus = &spi2, .config = &lora_config, .optional = true,
    HAL_PINS(
        {"cs", HAL_SOC_PIN_LOW(24)}, {"reset", HAL_PIN_LOW(xl9535, 14)}, {"busy", HAL_SOC_PIN(6)},
        {"interrupt", HAL_PIN(xl9535, 15)}
    )
);

/* The ESP32-C6 Wi-Fi/Bluetooth coprocessor on SDIO 14-19, held in reset
 * through its enable while Wi-Fi and Bluetooth are off. */
HAL_DEVICE(coprocessor, .driver = &esp_hosted_driver, HAL_PINS({"enable", HAL_PIN(xl9535, 12)}));

/* USB Host mode (core/usb/usb_host.c) on the P4's high-speed OTG port (pins
 * DM/DP), wired in parallel to the USB-A and the left USB-C; the right
 * USB-C is a USB-serial chip on UART0. One device at a time, on either.
 * No rails: the USB-A's TPS2051 switch is always enabled, fed from VCC_5V,
 * which only USB-C input supplies (the battery's boost doesn't reach it), so
 * a device on the USB-A is powered only while a USB-C cable is plugged in.
 * The left USB-C is a sink (5.1 k CC pull-downs) and never gives 5 V: a
 * device on it needs its own power, e.g. a powered hub. The PHY's supply
 * is XL9535 pin 8, on from boot. */
HAL_DEVICE(usb_host);

#define T_DISPLAY_P4_DEVICES                                                                      \
    &dphy_power, &io_power, &spi2_quiet, &i2c0, &i2c1, &xl9535, &battery, &speaker, &spi2, &sd_power, T_DISPLAY_P4_SD_DEVICES, &lora, \
        &coprocessor, &usb_host, &imu
