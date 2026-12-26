/* M5Stack Cardputer ADV. The rest is boards/m5stack-cardputer-common. */

#include "../m5stack-cardputer-common/cardputer.h"
#include "hal/drivers/audio/i2s.h"
#include "hal/drivers/keypad/tca8418.h"
#include "hal/hal_i2c.h"

/* The keyboard and ES8311 share I2C with the Cap-Bus connector. */
HAL_I2C_MASTER(i2c0, .port = 0, .sda = 8, .scl = 9, .pullup = true, .speed_hz = 400000);

/* Seven rows and eight columns, polled over I2C. */
static const tca8418_config_t keyboard_config = {.rows = 0x7F, .cols = 0xFF};
HAL_DEVICE(keyboard, .driver = &tca8418_driver, .bus = &i2c0, .address = 0x34, .config = &keyboard_config);

HAL_DEVICE(
    speaker, .driver = &es8311_audio_driver, .bus = &i2c0, .address = 0x18,
    HAL_PINS(
        {"bclk", HAL_SOC_PIN(41)}, {"lrclk", HAL_SOC_PIN(43)}, {"data", HAL_SOC_PIN(42)},
        {"data_in", HAL_SOC_PIN(46)}
    )
);

static const hal_wiring_preset_t wiring[] = {
    CARDPUTER_GROVE_UART_WIRING,
    CARDPUTER_RADIO_WIRING,
    CARDPUTER_SD_SPI_PRESET,
    {.type = "i2c", .label = "Cap-Bus I2C", .bus = &i2c0,
     HAL_PINS({"sda", HAL_SOC_PIN(8)}, {"scl", HAL_SOC_PIN(9)})},
};
HAL_BOARD_WITH_WIRING("M5Stack Cardputer ADV", wiring, CARDPUTER_DEVICES, &i2c0, &keyboard, &speaker);
