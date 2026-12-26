#include "external_modules.h"

#include <string.h>

#include "core_sdk/external_modules.h"
#include "core_sdk/nrf24.h"
#include "core_sdk/permission.h"
#include "hal/drivers/rf/cc1101.h"
#include "hal/drivers/rf/nrf24l01.h"
#include "hal/hal_gpio.h"
#include "hal/hal_spi.h"
#include "driver/gpio.h"

static const char *const s_names[] = {"cc1101", "nrf24"};
static const hal_driver_t *const s_drivers[] = {&cc1101_driver, &nrf24l01_driver};
static hal_pin_map_t s_pins[2];
static hal_device_state_t s_state;
static hal_device_t s_device;

static bool external_modules__radio_valid(bruce_external_radio_t radio) {
    return radio == BRUCE_EXTERNAL_CC1101 || radio == BRUCE_EXTERNAL_NRF24;
}

static const hal_device_t *external_modules__radio_bus(bruce_radio_wiring_t *out) {
    const hal_wiring_preset_t *preset = hal__wiring_preset("spi-radio", 0);
    const hal_device_t *bus = preset != NULL ? preset->bus : NULL;
    if (!hal_device_ready(bus) || bus->driver != &hal_spi_master_driver) return NULL;
    const hal_spi_master_config_t *spi = bus->config;
    int cs = hal_pin_soc_gpio(hal__wiring_pin(preset, "cs"));
    int control = hal_pin_soc_gpio(hal__wiring_pin(preset, "control"));
    if (cs < 0 || control < 0) return NULL;
    *out = (bruce_radio_wiring_t){spi->sck, spi->mosi, spi->miso, cs, control};
    return bus;
}

const char *external_modules__radio_preset(bruce_radio_wiring_t *out) {
    bruce_radio_wiring_t wiring;
    if (external_modules__radio_bus(&wiring) == NULL) return NULL;
    if (out != NULL) *out = wiring;
    return hal__wiring_preset("spi-radio", 0)->label;
}

static bool external_modules__radio_pin_valid(const bruce_radio_wiring_t *bus, int pin) {
    return pin != bus->sck && pin != bus->mosi && pin != bus->miso;
}

static bool external_modules__radio_pins_valid(bruce_external_radio_t radio, const bruce_radio_wiring_t *bus,
                                               int cs, int control) {
    return GPIO_IS_VALID_OUTPUT_GPIO(cs) && GPIO_IS_VALID_GPIO(control) &&
           (radio != BRUCE_EXTERNAL_NRF24 || GPIO_IS_VALID_OUTPUT_GPIO(control)) &&
           cs != control && external_modules__radio_pin_valid(bus, cs) &&
           external_modules__radio_pin_valid(bus, control);
}

bool external_modules__radio_wiring_saved(bruce_external_radio_t *out_radio, bruce_radio_wiring_t *out) {
    bruce_radio_wiring_t pins;
    if (out_radio == NULL || out == NULL || !external_modules__radio_preset(&pins)) return false;
    cJSON *profile = external_modules__config_get("radio");
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(profile, "type"));
    bool valid = external_modules__config_int(profile, "cs", &pins.cs) &&
                 external_modules__config_int(profile, "control", &pins.control);
    bruce_external_radio_t radio = BRUCE_EXTERNAL_RADIO_DISABLED;
    for (size_t i = 0; type != NULL && i < sizeof(s_names) / sizeof(s_names[0]); ++i) {
        if (strcmp(type, s_names[i]) == 0) radio = (bruce_external_radio_t)i;
    }
    cJSON_Delete(profile);
    if (!valid || !external_modules__radio_valid(radio) ||
        !external_modules__radio_pins_valid(radio, &pins, pins.cs, pins.control) ||
        external_modules__gpio_blocked(pins.cs) || external_modules__gpio_blocked(pins.control)) return false;
    *out_radio = radio;
    *out = pins;
    return true;
}

bool external_modules__radio_saved(bruce_external_radio_t *out_radio, bool *out_swap) {
    bruce_radio_wiring_t preset, wiring;
    bruce_external_radio_t radio;
    if (out_radio == NULL || out_swap == NULL || !external_modules__radio_preset(&preset) ||
        !external_modules__radio_wiring_saved(&radio, &wiring)) return false;
    if (wiring.cs == preset.cs && wiring.control == preset.control) *out_swap = false;
    else if (wiring.cs == preset.control && wiring.control == preset.cs) *out_swap = true;
    else return false;
    *out_radio = radio;
    return true;
}

bruce_result_t external_modules__radio_wiring_save(bruce_external_radio_t radio, const bruce_radio_wiring_t *wiring) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_CONFIG);
    if (permission != BRUCE_OK) return permission;
    bruce_radio_wiring_t pins;
    if (!external_modules__radio_preset(&pins)) return BRUCE_ERR_UNSUPPORTED;
    if (wiring == NULL) return external_modules__config_set("radio", NULL);
    if (!external_modules__radio_valid(radio) ||
        !external_modules__radio_pins_valid(radio, &pins, wiring->cs, wiring->control)) return BRUCE_ERR_INVALID_ARGUMENT;
    if (external_modules__gpio_blocked(wiring->cs) || external_modules__gpio_blocked(wiring->control))
        return BRUCE_ERR_BUSY;
    cJSON *profile = external_modules__config_radio(s_names[radio], wiring->cs, wiring->control);
    return profile != NULL ? external_modules__config_set("radio", profile) : BRUCE_ERR_NO_MEMORY;
}

bruce_result_t external_modules__radio_save(bruce_external_radio_t radio, bool swap) {
    if (radio == BRUCE_EXTERNAL_RADIO_DISABLED) return external_modules__radio_wiring_save(radio, NULL);
    bruce_radio_wiring_t pins;
    if (!external_modules__radio_preset(&pins)) return BRUCE_ERR_UNSUPPORTED;
    if (swap) {
        int cs = pins.cs;
        pins.cs = pins.control;
        pins.control = cs;
    }
    return external_modules__radio_wiring_save(radio, &pins);
}

bruce_result_t external_modules__radio_status(bruce_external_radio_t radio, bool *out_builtin) {
    if (!external_modules__radio_valid(radio) || out_builtin == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    const hal_device_t *device = hal_device_find(s_names[radio]);
    *out_builtin = device != NULL && device != &s_device;
    if (!hal_device_ready(device)) return BRUCE_ERR_NOT_FOUND;
    if (radio == BRUCE_EXTERNAL_NRF24) {
        bool connected = false;
        bruce_result_t result = nrf24__probe(&connected);
        return result == BRUCE_OK && !connected ? BRUCE_ERR_NOT_FOUND : result;
    }
    return BRUCE_OK;
}

void external_modules__radio_init(void) {
    bruce_external_radio_t radio;
    bruce_radio_wiring_t wiring, preset;
    if (!external_modules__radio_wiring_saved(&radio, &wiring)) return;
    const hal_device_t *bus = external_modules__radio_bus(&preset);
    if (bus == NULL) return;
    s_pins[0] = (hal_pin_map_t){.role = "cs", .pin = HAL_SOC_PIN_LOW(wiring.cs)};
    s_pins[1] = (hal_pin_map_t){.role = radio == BRUCE_EXTERNAL_CC1101 ? "gdo0" : "ce",
                               .pin = HAL_SOC_PIN(wiring.control)};
    s_device = (hal_device_t){.name = s_names[radio], .driver = s_drivers[radio], .bus = bus,
                              .pins = s_pins, .pin_count = 2, .optional = true, .state = &s_state};
    (void)hal__register_external(&s_device);
}
