#include "external_modules.h"

#include <string.h>

#include "core_sdk/permission.h"
#include "hal/drivers/gpio/aw9523.h"
#include "hal/drivers/gpio/xl9555.h"
#include "hal/hal_gpio.h"
#include "hal/hal_i2c.h"

typedef struct {
    const char *name;
    int first_address, last_address;
    const hal_driver_t *driver;
    const void *config;
} external_i2c_profile_t;

static const xl9555_config_t s_xl9555 = {.inputs = UINT16_MAX, .dynamic_outputs = true};
static const external_i2c_profile_t s_profiles[] = {
    [BRUCE_EXTERNAL_I2C] = {"i2c", 0x08, 0x77, NULL, NULL},
    [BRUCE_EXTERNAL_XL9555] = {"xl9555", 0x20, 0x27, &xl9555_driver, &s_xl9555},
    [BRUCE_EXTERNAL_AW9523] = {"aw9523", 0x58, 0x5b, &aw9523_driver, NULL},
};

static hal_device_t s_devices[sizeof(s_profiles) / sizeof(s_profiles[0])];
static hal_device_state_t s_states[sizeof(s_devices) / sizeof(s_devices[0])];
static hal_device_t s_bus;
static hal_device_state_t s_bus_state;

static const external_i2c_profile_t *external_i2c__profile(bruce_external_i2c_t type) {
    return (unsigned)type < sizeof(s_profiles) / sizeof(s_profiles[0]) ? &s_profiles[type] : NULL;
}

const char *external_modules__i2c_preset(bruce_external_i2c_t type, bruce_external_i2c_wiring_t *out) {
    const external_i2c_profile_t *profile = external_i2c__profile(type);
    const hal_wiring_preset_t *preset = hal__wiring_preset("i2c", 0);
    if (profile == NULL || preset == NULL) return NULL;
    if (out != NULL) {
        *out = (bruce_external_i2c_wiring_t){
            .sda = hal_pin_soc_gpio(hal__wiring_pin(preset, "sda")),
            .scl = hal_pin_soc_gpio(hal__wiring_pin(preset, "scl")),
            .address = type == BRUCE_EXTERNAL_I2C ? 0x48 : profile->first_address,
        };
    }
    return preset->label;
}

bool external_modules__i2c_saved(const char *id, bruce_external_i2c_t type,
                                 bruce_external_i2c_wiring_t *out) {
    bruce_external_i2c_wiring_t wiring;
    if (id == NULL || out == NULL || external_modules__i2c_preset(type, &wiring) == NULL) return false;
    const external_i2c_profile_t *profile = &s_profiles[type];
    cJSON *saved = external_modules__config_get(id);
    const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(saved, "type"));
    bool valid = kind != NULL && strcmp(kind, profile->name) == 0 &&
                 external_modules__config_int(saved, "address", &wiring.address) &&
                 wiring.address >= profile->first_address && wiring.address <= profile->last_address;
    cJSON_Delete(saved);
    if (valid) *out = wiring;
    return valid;
}

bruce_result_t external_modules__i2c_save(const char *id, bruce_external_i2c_t type,
                                          const bruce_external_i2c_wiring_t *wiring) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_CONFIG);
    if (result != BRUCE_OK) return result;
    const external_i2c_profile_t *profile = external_i2c__profile(type);
    const hal_wiring_preset_t *preset = hal__wiring_preset("i2c", 0);
    if (id == NULL || profile == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (wiring == NULL) return external_modules__config_set(id, NULL);
    if (preset == NULL) return BRUCE_ERR_UNSUPPORTED;
    if (wiring->address < profile->first_address || wiring->address > profile->last_address)
        return BRUCE_ERR_INVALID_ARGUMENT;

    if (preset->bus == NULL &&
        (external_modules__board_owns_gpio(hal_pin_soc_gpio(hal__wiring_pin(preset, "sda"))) ||
         external_modules__board_owns_gpio(hal_pin_soc_gpio(hal__wiring_pin(preset, "scl")))))
        return BRUCE_ERR_BUSY;
    const hal_device_t *owner = hal__i2c_address_owner(preset->bus, wiring->address);
    if (owner != NULL && owner != &s_devices[type]) {
        for (size_t i = 0; i < hal_board.device_count; ++i) {
            if (hal_board.devices[i] == owner) return BRUCE_ERR_BUSY;
        }
    }

    cJSON *saved = cJSON_CreateObject();
    if (cJSON_AddStringToObject(saved, "type", profile->name) &&
        cJSON_AddNumberToObject(saved, "address", wiring->address))
        return external_modules__config_set(id, saved);
    cJSON_Delete(saved);
    return BRUCE_ERR_NO_MEMORY;
}

void external_modules__i2c_init(void) {
    const hal_wiring_preset_t *preset = hal__wiring_preset("i2c", 0);
    if (preset == NULL) return;
    const hal_device_t *bus = preset->bus;
    /* One instance of each I2C type registers (addressed by its fixed HAL name). */
    external_config_entry_t entries[HAL_EXTERNAL_INSTANCES_MAX];
    size_t count = external_modules__config_list(entries, HAL_EXTERNAL_INSTANCES_MAX);
    for (size_t e = 0; e < count; ++e) {
        size_t i = 0;
        bool found = false;
        for (size_t t = 0; t < sizeof(s_profiles) / sizeof(s_profiles[0]); ++t) {
            if (strcmp(entries[e].type, s_profiles[t].name) == 0) { i = t; found = true; }
        }
        bruce_external_i2c_wiring_t wiring;
        if (!found || hal_device_find(s_profiles[i].name) != NULL ||
            !external_modules__i2c_saved(entries[e].id, (bruce_external_i2c_t)i, &wiring)) continue;
        if (bus == NULL) {
            s_bus = (hal_device_t){
                .name = "external_i2c", .driver = &hal_i2c_master_driver, .config = preset->config,
                .pins = preset->pins, .pin_count = preset->pin_count, .state = &s_bus_state,
            };
            if (hal__register_external(&s_bus) != BRUCE_OK) return;
            bus = &s_bus;
        }
        const external_i2c_profile_t *profile = &s_profiles[i];
        s_devices[i] = (hal_device_t){
            .name = profile->name, .driver = profile->driver, .config = profile->config,
            .bus = bus, .address = wiring.address, .state = &s_states[i], .optional = true,
        };
        (void)hal__register_external(&s_devices[i]);
    }
}

bruce_result_t external_modules__i2c_status(bruce_external_i2c_t type, unsigned *out_levels) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_CONFIG);
    if (result != BRUCE_OK) return result;
    if (external_i2c__profile(type) == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    const hal_device_t *device = &s_devices[type];
    if (!hal_device_ready(device)) return BRUCE_ERR_NOT_FOUND;
    if (type == BRUCE_EXTERNAL_I2C) {
        i2c_master_bus_handle_t bus = hal_i2c_bus(device->bus);
        if (bus == NULL) return BRUCE_ERR_NOT_FOUND;
        esp_err_t error = i2c_master_probe(bus, device->address, 100);
        if (error == ESP_ERR_NOT_FOUND) return BRUCE_ERR_NOT_FOUND;
        return error == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
    }
    unsigned levels = 0;
    for (unsigned i = 0; i < 16; ++i) {
        const hal_pin_t pin = {.controller = device, .number = i};
        bool high;
        result = hal_pin_get(&pin, &high);
        if (result != BRUCE_OK) return result;
        if (high) levels |= 1u << i;
    }
    if (out_levels != NULL) *out_levels = levels;
    return BRUCE_OK;
}
