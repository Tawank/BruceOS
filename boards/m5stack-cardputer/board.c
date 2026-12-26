/* M5Stack Cardputer. The rest is boards/m5stack-cardputer-common. */

#include "../m5stack-cardputer-common/cardputer.h"
#include "hal/drivers/audio/i2s.h"
#include "hal/drivers/audio/pdm_mic.h"
#include "hal/drivers/keypad/matrix.h"
#include "hal/hal_i2c.h"

/* GPIO 1 and 2 must not be scanned as inputs too: they are the Grove port's,
 * and a module's signals there would look like keys. */
HAL_DEVICE(
    keyboard, .driver = &matrix_keypad_driver,
    HAL_PINS(
        {"out0", HAL_SOC_PIN(8)}, {"out1", HAL_SOC_PIN(9)}, {"out2", HAL_SOC_PIN(11)},
        {"in0", HAL_SOC_PIN(13)}, {"in1", HAL_SOC_PIN(15)}, {"in2", HAL_SOC_PIN(3)}, {"in3", HAL_SOC_PIN(4)},
        {"in4", HAL_SOC_PIN(5)}, {"in5", HAL_SOC_PIN(6)}, {"in6", HAL_SOC_PIN(7)}
    )
);

HAL_DEVICE(
    speaker, .driver = &i2s_audio_driver,
    HAL_PINS({"bclk", HAL_SOC_PIN(41)}, {"lrclk", HAL_SOC_PIN(43)}, {"data", HAL_SOC_PIN(42)})
);

/* Clocked by the speaker's lrclk pin: only one of them runs at a time. */
HAL_DEVICE(mic, .driver = &pdm_mic_driver, HAL_PINS({"clock", HAL_SOC_PIN(43)}, {"data", HAL_SOC_PIN(46)}));

static const hal_i2c_master_config_t external_i2c = {
    .port = 0, .sda = 2, .scl = 1, .pullup = true, .speed_hz = 100000,
};
static const hal_wiring_preset_t wiring[] = {
    {.type = "i2c", .label = "Grove I2C", .config = &external_i2c,
     HAL_PINS({"sda", HAL_SOC_PIN(2)}, {"scl", HAL_SOC_PIN(1)})},
    CARDPUTER_GROVE_UART_WIRING,
    CARDPUTER_RADIO_WIRING,
    CARDPUTER_SD_SPI_PRESET,
};
HAL_BOARD_WITH_WIRING("M5Stack Cardputer", wiring, CARDPUTER_DEVICES, &keyboard, &speaker, &mic);
