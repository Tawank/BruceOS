/* LilyGO T-Deck MAX: what the HAL drives so far. Wiring from LilyGO's
 * TDeckMaxBoard.h; more devices move here as their drivers join the HAL. */

#include "hal/drivers/audio/i2s.h"
#include "hal/drivers/battery/bq27220.h"
#include "hal/drivers/charger/sy6970.h"
#include "hal/drivers/display/uc8253.h"
#include "hal/drivers/gpio/xl9555.h"
#include "hal/drivers/haptic/drv2605.h"
#include "hal/drivers/imu/bhi260ap.h"
#include "hal/drivers/keypad/tca8418.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/drivers/rf/sx1262.h"
#include "hal/drivers/touch/cst3530.h"
#include "hal/hal.h"
#include "hal/hal_hog.h"
#include "hal/hal_i2c.h"
#include "hal/hal_rail.h"
#include "hal/hal_spi.h"

/* Off the shared SPI bus from boot, as LilyGO's firmware does, until
 * their drivers take over: LoRa, SD card and e-paper. */
static const hal_hog_config_t spi2_quiet_config = {.active = false};
HAL_DEVICE(
    spi2_quiet, .driver = &hal_hog_driver, .config = &spi2_quiet_config,
    HAL_PINS(
        {"lora-cs", HAL_SOC_PIN_LOW(3)}, {"lora-reset", HAL_SOC_PIN_LOW(4)}, {"sd-cs", HAL_SOC_PIN_LOW(48)},
        {"display-cs", HAL_SOC_PIN_LOW(34)}
    )
);

/* Keyboard, touch, XL9555, ES8311, BQ27220, SY6970. */
static const hal_i2c_master_config_t i2c0_config = {
    .port = 0, .sda = 13, .scl = 14, .pullup = true, .speed_hz = 400000
};
HAL_DEVICE(i2c0, .driver = &hal_i2c_master_driver, .config = &i2c0_config);

/* SD card (CS 48), e-paper (CS 34) and LoRa (CS 3); their drivers add
 * themselves to it. Transfers up to 4096 bytes, as they set it up before. */
static const hal_spi_master_config_t spi2_config = {
    .host = SPI2_HOST, .sck = 36, .mosi = 33, .miso = 47, .max_transfer = 4096
};
HAL_DEVICE(spi2, .driver = &hal_spi_master_driver, .config = &spi2_config);

/* No driver yet: core/storage sets it up on spi2. */
HAL_DEVICE(sd, .bus = &spi2, HAL_PINS({"cs", HAL_SOC_PIN_LOW(48)}));

/* GDEQ031T10 (UC8253), 240x320. BUSY is low while the panel works. */
static const uc8253_config_t display_config = {.width = 240, .height = 320};
HAL_DEVICE(
    display, .driver = &uc8253_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS(
        {"cs", HAL_SOC_PIN_LOW(34)}, {"dc", HAL_SOC_PIN(35)}, {"reset", HAL_SOC_PIN_LOW(9)},
        {"busy", HAL_SOC_PIN_LOW(37)}
    )
);

/* The front light. LilyGO runs it at 50/255: full power can brown out the
 * board, so 255 is 64 here. */
static const pwm_led_config_t backlight_config = {
    .timer = LEDC_TIMER_0,
    .channel = LEDC_CHANNEL_7,
    .freq_hz = 256,
    .resolution_bits = 13,
    .max = 64,
    .fade = true
};
HAL_DEVICE(
    backlight, .driver = &pwm_led_driver, .config = &backlight_config, HAL_PINS({"led", HAL_SOC_PIN(41)})
);

/* Outputs at boot: 4 internal LoRa antenna, 6 speaker amplifier on,
 * 7 touch and 9 keyboard out of reset, whichever code then drives them. */
static const xl9555_config_t xl9555_config = {.levels = (1u << 4) | (1u << 6) | (1u << 7) | (1u << 9)};
HAL_DEVICE(xl9555, .driver = &xl9555_driver, .bus = &i2c0, .address = 0x20, .config = &xl9555_config);

HAL_DEVICE(battery, .driver = &bq27220_driver, .bus = &i2c0, .address = 0x55);
/* Early boards have a BQ25896 at 0x6B instead (LilyGO's "deprecated"). */
HAL_DEVICE(charger, .driver = &sy6970_driver, .bus = &i2c0, .address = 0x6A, .optional = true);

HAL_DEVICE(
    touch, .driver = &cst3530_driver, .bus = &i2c0, .address = 0x1A,
    HAL_PINS({"reset", HAL_PIN_LOW(xl9555, 7)}, {"interrupt", HAL_SOC_PIN_LOW(12)})
);

/* 4 rows and 10 columns, BlackBerry style. */
static const tca8418_config_t keyboard_config = {.rows = 0x0F, .cols = 0x03FF};
HAL_DEVICE(
    keyboard, .driver = &tca8418_driver, .bus = &i2c0, .address = 0x34, .config = &keyboard_config,
    HAL_PINS({"reset", HAL_PIN_LOW(xl9555, 9)}, {"interrupt", HAL_SOC_PIN_LOW(15)})
);

/* Keyboard backlight, PWM as LilyGO's analogWrite() (1 kHz). LEDC timer 0
 * and channel 7 are the display backlight's, timer 1 and channel 6 the buzzer's. */
static const pwm_led_config_t keyboard_light_config = {
    .timer = LEDC_TIMER_2, .channel = LEDC_CHANNEL_5, .freq_hz = 1000
};
HAL_DEVICE(
    keyboard_light, .driver = &pwm_led_driver, .config = &keyboard_light_config,
    HAL_PINS({"led", HAL_SOC_PIN(42)})
);

/* Kept through an ESP restart: the modem stays registered, the IMU keeps its firmware. */
HAL_RAIL(modem_power, .enable = HAL_PIN(xl9555, 0), .keep = true);
HAL_RAIL(gps_power, .enable = HAL_PIN(xl9555, 2));
HAL_RAIL(imu_power, .enable = HAL_PIN(xl9555, 3), .keep = true); /* BHI260AP's 1.8 V. */

/* No reset line; HIRQ on GPIO 21 for when it runs firmware. */
HAL_DEVICE(
    imu, .driver = &bhi260ap_driver, .bus = &i2c0, .address = 0x28, HAL_PINS({"interrupt", HAL_SOC_PIN(21)}),
    HAL_RAILS(&imu_power)
);

/* Vibration motor: the DRV2605's power and enable (M_EN). */
HAL_RAIL(motor_power, .enable = HAL_PIN(xl9555, 5));
HAL_DEVICE(motor, .driver = &drv2605_driver, .bus = &i2c0, .address = 0x5A, HAL_RAILS(&motor_power));

/* SX1262 on spi2, powered by LORA_EN. A 2.4 V TCXO on DIO3 and the
 * antenna switch on DIO2, as LilyGO's RadioLib setup (setTCXO(2.4)). */
HAL_RAIL(lora_power, .enable = HAL_PIN(xl9555, 1));
static const sx1262_config_t lora_config = {.tcxo_code = 0x04, .tcxo_delay_us = 5000, .dio2_rf_switch = true};
HAL_DEVICE(
    lora, .driver = &sx1262_driver, .bus = &spi2, .config = &lora_config,
    HAL_PINS(
        {"cs", HAL_SOC_PIN_LOW(3)}, {"reset", HAL_SOC_PIN_LOW(4)}, {"busy", HAL_SOC_PIN(6)},
        {"interrupt", HAL_SOC_PIN(5)}
    ),
    HAL_RAILS(&lora_power)
);

/* No drivers yet: core/gps and core/cellular drive them through these. */
HAL_DEVICE(gps, HAL_RAILS(&gps_power));
HAL_DEVICE(
    modem,
    HAL_PINS(
        {"pwrkey", HAL_PIN(xl9555, 8)}, /* High presses the A7682E's power key. */
        {"audio-select", HAL_PIN(xl9555, 10)}
    ), /* High: speaker and mic to the modem. */
    HAL_RAILS(&modem_power)
);

/* ES8311 speaker and microphone. GPIO 40 is ESP data out, 17 data in. */
HAL_DEVICE(
    speaker, .driver = &es8311_audio_driver, .bus = &i2c0, .address = 0x18,
    HAL_PINS({"bclk", HAL_SOC_PIN(39)}, {"lrclk", HAL_SOC_PIN(18)}, {"data", HAL_SOC_PIN(40)},
             {"data_in", HAL_SOC_PIN(17)}, {"mclk", HAL_SOC_PIN(38)})
);

HAL_BOARD(
    "LilyGO T-Deck MAX", &spi2_quiet, &i2c0, &spi2, &sd, &display, &backlight, &xl9555, &battery, &charger,
    &touch, &keyboard, &keyboard_light, &modem_power, &gps_power, &imu_power, &imu, &motor_power, &motor,
    &lora_power, &lora, &gps, &modem, &speaker
);
