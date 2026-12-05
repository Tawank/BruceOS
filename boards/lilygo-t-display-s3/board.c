/* LilyGO T-Display S3: what the HAL drives so far. Wiring from the legacy
 * pins_arduino.h; more devices move here as their drivers join the HAL.
 * Everything else still comes from sdkconfig.defaults. */

#include "hal/hal.h"
#include "hal/hal_hog.h"

/* GPIO 15 high powers the battery-sense path and, on battery, keeps the
 * board on (legacy PIN_POWER_ON). Low powers it off. */
static const hal_hog_config_t power_hold_config = {.active = true};
HAL_DEVICE(
    power_hold, .driver = &hal_hog_driver, .config = &power_hold_config, HAL_PINS({"hold", HAL_SOC_PIN(15)})
);

HAL_BOARD("LilyGO T-Display S3", &power_hold);
