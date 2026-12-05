/* LilyGO T-Embed CC1101: what the HAL drives so far. Wiring from the legacy
 * pins_arduino.h (its T_EMBED_1101 branch); more devices move here as their
 * drivers join the HAL. Everything else still comes from sdkconfig.defaults. */

#include "hal/hal.h"
#include "hal/hal_hog.h"

/* GPIO 15 high latches the peripheral power rail on (legacy PIN_POWER_ON,
 * "Power on CC1101 and LED", set first thing in interface.cpp; it feeds the
 * display and SD card too). Left low the ESP32-S3 still boots off USB, but
 * the display, SD card and radio stay unpowered. Low powers it off. */
static const hal_hog_config_t power_hold_config = {.active = true};
HAL_DEVICE(
    power_hold, .driver = &hal_hog_driver, .config = &power_hold_config, HAL_PINS({"hold", HAL_SOC_PIN(15)})
);

HAL_BOARD("LilyGO T-Embed CC1101", &power_hold);
