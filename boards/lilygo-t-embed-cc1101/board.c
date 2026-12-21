/* LilyGO T-Embed CC1101. Wiring from the legacy pins_arduino.h, its
 * T_EMBED_1101 branch. */

#include "hal/drivers/audio/i2s.h"
#include "hal/drivers/audio/pdm_mic.h"
#include "hal/drivers/battery/bq27220.h"
#include "hal/drivers/charger/sy6970.h"
#include "hal/drivers/display/lcd.h"
#include "hal/drivers/encoder/quadrature.h"
#include "hal/drivers/ir/rmt_ir.h"
#include "hal/drivers/led/pwm_led.h"
#include "hal/drivers/led/ws2812.h"
#include "hal/drivers/rf/cc1101.h"
#include "hal/drivers/rf/nrf24l01.h"
#include "hal/drivers/sd/spi.h"
#include "hal/hal.h"
#include "hal/hal_hog.h"
#include "hal/hal_i2c.h"
#include "hal/hal_spi.h"

/* GPIO 15 high latches the peripheral power rail on (legacy PIN_POWER_ON,
 * "Power on CC1101 and LED", set first thing in interface.cpp; it feeds the
 * display and SD card too). Left low the ESP32-S3 still boots off USB, but
 * the display, SD card and radio stay unpowered. Low powers it off. */
HAL_HOG(power_hold, true, {"hold", HAL_SOC_PIN(15)});

/* Everything on the shared SPI wires kept off MISO from boot, until its own
 * driver takes it, as the legacy _setup_gpio() does: chip selects high, the
 * NRF24 shield's CE low. Without it the shield's floating CS (44) lets the
 * NRF24 talk over the SD card. */
HAL_HOG(
    spi2_quiet, false,
    {"cc1101-cs", HAL_SOC_PIN_LOW(12)}, {"display-cs", HAL_SOC_PIN_LOW(41)},
    {"sd-cs", HAL_SOC_PIN_LOW(13)}, {"nrf24-cs", HAL_SOC_PIN_LOW(44)}, {"nrf24-ce", HAL_SOC_PIN(43)}
);

/* Grove port and the BQ27220 (legacy GROVE_SDA/GROVE_SCL). */
HAL_I2C_MASTER(i2c0, .port = 0, .sda = 8, .scl = 18, .pullup = true, .speed_hz = 400000);

HAL_DEVICE(battery, .driver = &bq27220_driver, .bus = &i2c0, .address = 0x55);

/* BQ25896 charger. Its OTG pin is pulled up to VSYS, so 5 V out of the USB
 * port (USB host) is a register write; /QON is the PWR key, which brings the
 * board back from ship mode (power off). */
HAL_DEVICE(charger, .driver = &bq25896_driver, .bus = &i2c0, .address = 0x6B);

/* The display, the SD card and the CC1101 share these wires (legacy TFT_*,
 * SD and CC1101 pins), so one host drives them all. A frame goes in one
 * transfer. */
HAL_SPI_MASTER(
    spi2, .host = SPI2_HOST, .sck = 11, .mosi = 9, .miso = 10, .max_transfer = LCD_FRAME_TRANSFER(170, 320)
);

HAL_DEVICE(sd, .driver = &sd_spi_driver, .bus = &spi2, HAL_PINS({"cs", HAL_SOC_PIN_LOW(13)}));

/* Powered by power_hold. Its probe also parks CS high, so the radio stays
 * off MISO while the SD card and display use the bus. GDO0 (3) carries
 * the OOK data both ways; GDO2 (38) is wired but unused. SW0 (48) and SW1 (47)
 * pick the antenna filter, from LilyGO's examples: SW1 alone 315 MHz, both
 * 433 MHz, SW0 alone 868/915 MHz. */
static const cc1101_config_t cc1101_config = {
    .band_select = {[CC1101_BAND_315] = 0x2, [CC1101_BAND_433] = 0x3, [CC1101_BAND_868] = 0x1}
};
HAL_DEVICE(
    cc1101, .driver = &cc1101_driver, .bus = &spi2, .config = &cc1101_config,
    HAL_PINS(
        {"cs", HAL_SOC_PIN_LOW(12)}, {"gdo0", HAL_SOC_PIN(3)}, {"gdo2", HAL_SOC_PIN(38)},
        {"band0", HAL_SOC_PIN(48)}, {"band1", HAL_SOC_PIN(47)}
    )
);

/* ST7789, 170x320. Reset (40) is also I2S LRCLK: it only pulses
 * when the panel starts, before audio drives the pin. */
/* Colors as the legacy TFT_eSPI firmware set them: LCMCTRL 0x0C clears
 * XBGR, which would otherwise invert MADCTL's BGR bit, and MADCTL then says
 * BGR. Some of these panels power up with XBGR set and others don't, so
 * neither can be left to the default: red and blue came out swapped. */
static const lcd_init_cmd_t display_init[] = {
    {0xC0, 1, {0x0C}}, /* LCMCTRL */
};
static const lcd_config_t display_config = {
    .pclk_hz = 80000000, /* As the legacy TFT_eSPI SPI_FREQUENCY: a frame goes in half the time. */
    .gap = LCD_GAP_170X320,
    .bgr = true,
    .init = display_init,
    .init_count = sizeof(display_init) / sizeof(display_init[0]),
};
HAL_DEVICE(
    display, .driver = &st7789_driver, .bus = &spi2, .config = &display_config,
    HAL_PINS({"cs", HAL_SOC_PIN_LOW(41)}, {"dc", HAL_SOC_PIN(16)}, {"reset", HAL_SOC_PIN_LOW(40)})
);

/* Its boost converter flickers at a literal 100% duty cycle, and flashes
 * on the 256 Hz, 13-bit PWM the other boards use. Driven as the legacy
 * firmware's analogWrite() did, which worked: 1 kHz, 8 bits, capped at 254.
 * (LilyGO's own firmware only switches it on and off.) */
static const pwm_led_config_t backlight_config = {
    .timer = LEDC_TIMER_0,
    .channel = LEDC_CHANNEL_7,
    .freq_hz = 1000,
    .resolution_bits = 8,
    .max = 254,
    .fade = true
};
HAL_DEVICE(
    backlight, .driver = &pwm_led_driver, .config = &backlight_config, HAL_PINS({"led", HAL_SOC_PIN(21)})
);

/* The 8 WS2812B LEDs around the encoder (legacy RGB_LED, LED_COUNT 8,
 * GRB), powered by power_hold's rail; core/led runs the LED settings on them. */
static const ws2812_config_t leds_config = {.count = 8};
HAL_DEVICE(leds, .driver = &ws2812_driver, .config = &leds_config, HAL_PINS({"data", HAL_SOC_PIN(14)}));

HAL_DEVICE(
    speaker, .driver = &i2s_audio_driver,
    HAL_PINS({"bclk", HAL_SOC_PIN(46)}, {"lrclk", HAL_SOC_PIN(40)}, {"data", HAL_SOC_PIN(7)})
);

HAL_DEVICE(mic, .driver = &pdm_mic_driver, HAL_PINS({"clock", HAL_SOC_PIN(39)}, {"data", HAL_SOC_PIN(42)}));

/* Only the Plus version has it; on the others the NRF24 app reports none. */
HAL_DEVICE(
    nrf24, .driver = &nrf24l01_driver, .bus = &spi2, HAL_PINS({"cs", HAL_SOC_PIN_LOW(44)}, {"ce", HAL_SOC_PIN(43)})
);

HAL_DEVICE(ir, .driver = &rmt_ir_driver, HAL_PINS({"tx", HAL_SOC_PIN(2)}, {"rx", HAL_SOC_PIN(1)}));

/* Two steps a detent, as the legacy RotaryDecoder had it. */
static const quadrature_config_t encoder_config = {.steps_per_detent = 2, .detents_per_turn = 24};
HAL_DEVICE(
    encoder, .driver = &quadrature_driver, .config = &encoder_config,
    HAL_PINS({"a", HAL_SOC_PIN(4)}, {"b", HAL_SOC_PIN(5)})
);

/* The encoder's push, and the back key. */
HAL_DEVICE(buttons, HAL_PINS({"select", HAL_SOC_PIN_LOW(0)}, {"esc", HAL_SOC_PIN_LOW(6)}));

static const hal_wiring_preset_t wiring[] = {
    {.type = "i2c", .label = "Grove I2C", .bus = &i2c0,
     HAL_PINS({"sda", HAL_SOC_PIN(8)}, {"scl", HAL_SOC_PIN(18)})},
};

HAL_BOARD_WITH_WIRING(
    "LilyGO T-Embed CC1101", wiring, &spi2_quiet, &power_hold, &i2c0, &battery, &charger, &spi2, &cc1101, &sd,
    &display, &backlight, &leds, &speaker, &mic, &nrf24, &ir, &encoder, &buttons
);
