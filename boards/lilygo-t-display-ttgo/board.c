/* LilyGO T-Display (original TTGO): what the HAL drives so far. Wiring from
 * the legacy pins_arduino.h; more devices move here as their drivers join
 * the HAL. Everything else still comes from sdkconfig.defaults. */

#include "hal/hal.h"
#include "hal/hal_hog.h"

/* GPIO 14 high switches on the battery-sense voltage divider (legacy
 * ADC_EN); without it the battery reads wrong. */
static const hal_hog_config_t power_hold_config = {.active = true};
HAL_DEVICE(
    power_hold, .driver = &hal_hog_driver, .config = &power_hold_config, HAL_PINS({"hold", HAL_SOC_PIN(14)})
);

HAL_BOARD("LilyGO T-Display", &power_hold);
