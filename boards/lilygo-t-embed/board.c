/* LilyGO T-Embed (no CC1101): what the HAL drives so far. Wiring from the
 * legacy pins_arduino.h (its plain T_EMBED branch); more devices move here
 * as their drivers join the HAL. The ST7789 display, encoder, button and
 * ADC battery still come from sdkconfig.defaults. */

#include "hal/hal.h"
#include "hal/hal_hog.h"
#include "hal/hal_spi.h"

/* GPIO 46 high latches the peripheral power rail on (legacy PIN_POWER_ON,
 * set first thing in interface.cpp). Left low the ESP32-S3 still boots off
 * USB, but the display and SD card stay unpowered. Low powers it off. */
static const hal_hog_config_t power_hold_config = {.active = true};
HAL_DEVICE(
    power_hold, .driver = &hal_hog_driver, .config = &power_hold_config, HAL_PINS({"hold", HAL_SOC_PIN(46)})
);

/* The SD card's own bus; nothing else is on it on this board. Transfers up
 * to 4096 bytes, as core/storage set it up before. */
static const hal_spi_master_config_t spi3_config = {
    .host = SPI3_HOST, .sck = 40, .mosi = 41, .miso = 38, .max_transfer = 4096
};
HAL_DEVICE(spi3, .driver = &hal_spi_master_driver, .config = &spi3_config);

/* No driver yet: core/storage sets it up on spi3. */
HAL_DEVICE(sd, .bus = &spi3, HAL_PINS({"cs", HAL_SOC_PIN_LOW(39)}));

HAL_BOARD("LilyGO T-Embed", &power_hold, &spi3, &sd);
