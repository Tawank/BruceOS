#include "external_modules.h"

#include <string.h>

#include "core_sdk/permission.h"
#include "driver/gpio.h"
#include "soc/soc_caps.h"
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

/* ---- I2C bus registry (mirrors the SPI bus registry in external_radio.c) --- */

#define EXTERNAL_I2C_BUSES 2
/* No hardware controller: a software bus's config.port never matches I2C_NUM_*. */
#define EXTERNAL_SOFT_I2C_PORT 0x7F

typedef struct {
    hal_i2c_master_config_t config;
    hal_device_t device;
    hal_device_state_t state;
    char name[BRUCE_EXTERNAL_ID_SIZE];
    bool used;
} external_i2c_bus_t;
static external_i2c_bus_t s_i2c_buses[EXTERNAL_I2C_BUSES];

/* Either I2C bus kind carries a hal_i2c_master_config_t and is picked the same way. */
static bool external_modules__is_i2c_bus(const hal_device_t *device) {
    return device != NULL && device->config != NULL &&
           (device->driver == &hal_i2c_master_driver || device->driver == &hal_soft_i2c_driver);
}

typedef struct {
    int sda, scl;
    int8_t port;
    const hal_device_t *match; /* bus with the same pins */
    bool port_used;            /* any bus already on `port` */
} external_i2c_scan_t;

static void external_modules__i2c_bus_scan(const hal_device_t *device, void *context) {
    external_i2c_scan_t *scan = context;
    if (!external_modules__is_i2c_bus(device)) return;
    const hal_i2c_master_config_t *cfg = device->config;
    if (cfg->sda == scan->sda && cfg->scl == scan->scl) scan->match = device;
    if (cfg->port == scan->port) scan->port_used = true;
}

const hal_device_t *external_modules__i2c_find_bus(int sda, int scl) {
    external_i2c_scan_t scan = {.sda = sda, .scl = scl, .port = -1};
    hal__for_each(external_modules__i2c_bus_scan, &scan);
    return scan.match;
}

typedef struct {
    int gpio;
    const char *name;
} external_i2c_owner_t;

static void external_modules__i2c_pin_scan(const hal_device_t *device, void *context) {
    external_i2c_owner_t *query = context;
    if (query->name != NULL || !external_modules__is_i2c_bus(device)) return;
    const hal_i2c_master_config_t *cfg = device->config;
    if (cfg->sda == query->gpio || cfg->scl == query->gpio) query->name = device->name;
}

/* The I2C bus (board or extmod) whose SDA/SCL is `gpio`, by name; NULL if none. A
 * bus holds its pins in its config, not as HAL pins, so hal__pin_owner misses them
 * -- this lets the GPIO list still show them as taken. */
const char *external_modules__i2c_pin_owner(int gpio) {
    if (gpio < 0) return NULL;
    external_i2c_owner_t query = {.gpio = gpio, .name = NULL};
    hal__for_each(external_modules__i2c_pin_scan, &query);
    return query.name;
}

static bool external_modules__i2c_bus_valid(int sda, int scl) {
    return GPIO_IS_VALID_OUTPUT_GPIO(sda) && GPIO_IS_VALID_OUTPUT_GPIO(scl) && sda != scl;
}

/* Register an extmod I2C bus wired to these pins, named by its instance id; reuse
 * a bus already on them. A hardware bus takes a free I2C controller (NULL when none
 * is free); a software bus is bit-banged and needs no controller. */
static const hal_device_t *external_modules__i2c_register_bus(const char *id, int sda, int scl,
                                                             bool software) {
    const hal_device_t *match = external_modules__i2c_find_bus(sda, scl);
    if (match != NULL) return match;
    for (size_t b = 0; b < EXTERNAL_I2C_BUSES; ++b) {
        if (s_i2c_buses[b].used) continue;
        external_i2c_bus_t *s = &s_i2c_buses[b];
        if (software) {
            s->config = (hal_i2c_master_config_t){
                .port = EXTERNAL_SOFT_I2C_PORT, .sda = sda, .scl = scl, .pullup = true, .speed_hz = 100000
            };
            strlcpy(s->name, id, sizeof(s->name));
            s->device = (hal_device_t){
                .name = s->name, .driver = &hal_soft_i2c_driver, .config = &s->config, .state = &s->state
            };
            if (hal__register_external(&s->device) == BRUCE_OK) {
                s->used = true;
                return &s->device;
            }
            return NULL;
        }
        for (int8_t port = 0; port < SOC_I2C_NUM; ++port) {
            external_i2c_scan_t scan = {.sda = sda, .scl = scl, .port = port};
            hal__for_each(external_modules__i2c_bus_scan, &scan);
            if (scan.port_used) continue; /* controller taken by the board */
            s->config = (hal_i2c_master_config_t){
                .port = port, .sda = sda, .scl = scl, .pullup = true, .speed_hz = 400000
            };
            strlcpy(s->name, id, sizeof(s->name));
            s->device = (hal_device_t){
                .name = s->name, .driver = &hal_i2c_master_driver, .config = &s->config, .state = &s->state
            };
            if (hal__register_external(&s->device) == BRUCE_OK) {
                s->used = true;
                return &s->device;
            }
        }
        break; /* a free slot that could not be set up on any controller */
    }
    return NULL;
}

bool external_modules__i2c_bus_saved(const char *id, bruce_external_i2c_bus_t *out) {
    if (id == NULL || out == NULL) return false;
    cJSON *profile = external_modules__config_get(id);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(profile, "type"));
    bruce_external_i2c_bus_t bus = {0};
    bool valid = type != NULL && strcmp(type, "i2cbus") == 0 &&
                 external_modules__config_int(profile, "sda", &bus.sda) &&
                 external_modules__config_int(profile, "scl", &bus.scl);
    int software = 0;
    (void)external_modules__config_int(profile, "soft", &software); /* Absent: hardware. */
    bus.software = software != 0;
    cJSON_Delete(profile);
    if (!valid || !external_modules__i2c_bus_valid(bus.sda, bus.scl)) return false;
    strlcpy(bus.name, id, sizeof(bus.name));
    *out = bus;
    return true;
}

bruce_result_t external_modules__i2c_bus_save(const char *id, const bruce_external_i2c_bus_t *wiring) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_CONFIG);
    if (permission != BRUCE_OK) return permission;
    if (id == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (wiring == NULL) return external_modules__config_set(id, NULL);
    if (!external_modules__i2c_bus_valid(wiring->sda, wiring->scl)) return BRUCE_ERR_INVALID_ARGUMENT;
    cJSON *profile = cJSON_CreateObject();
    if (cJSON_AddStringToObject(profile, "type", "i2cbus") &&
        cJSON_AddNumberToObject(profile, "sda", wiring->sda) &&
        cJSON_AddNumberToObject(profile, "scl", wiring->scl) &&
        cJSON_AddNumberToObject(profile, "soft", wiring->software ? 1 : 0))
        return external_modules__config_set(id, profile);
    cJSON_Delete(profile);
    return BRUCE_ERR_NO_MEMORY;
}

typedef struct {
    bruce_external_i2c_bus_t *out;
    size_t capacity;
    size_t count;
} external_i2c_list_t;

static void external_modules__i2c_bus_add(const hal_device_t *device, void *context) {
    external_i2c_list_t *list = context;
    if (!external_modules__is_i2c_bus(device) || list->count >= list->capacity) return;
    const hal_i2c_master_config_t *cfg = device->config;
    for (size_t i = 0; i < list->count; ++i)
        if (list->out[i].sda == cfg->sda && list->out[i].scl == cfg->scl) return;
    bool from_extmod = false;
    for (size_t b = 0; b < EXTERNAL_I2C_BUSES; ++b)
        if (s_i2c_buses[b].used && &s_i2c_buses[b].device == device) from_extmod = true;
    bruce_external_i2c_bus_t *slot = &list->out[list->count++];
    strlcpy(slot->name, device->name != NULL ? device->name : "i2c", sizeof(slot->name));
    slot->sda = cfg->sda;
    slot->scl = cfg->scl;
    slot->from_board = !from_extmod;
    slot->software = device->driver == &hal_soft_i2c_driver;
}

size_t external_modules__i2c_buses(bruce_external_i2c_bus_t *out, size_t capacity) {
    if (out == NULL || capacity == 0) return 0;
    external_i2c_list_t list = {.out = out, .capacity = capacity};
    hal__for_each(external_modules__i2c_bus_add, &list);
    /* Include extmod buses saved but not yet registered (e.g. added since boot). */
    external_config_entry_t entries[HAL_EXTERNAL_INSTANCES_MAX];
    size_t count = external_modules__config_list(entries, HAL_EXTERNAL_INSTANCES_MAX);
    for (size_t e = 0; e < count && list.count < capacity; ++e) {
        if (strcmp(entries[e].type, "i2cbus") != 0) continue;
        bruce_external_i2c_bus_t bus;
        if (!external_modules__i2c_bus_saved(entries[e].id, &bus)) continue;
        bool known = false;
        for (size_t i = 0; i < list.count; ++i)
            if (out[i].sda == bus.sda && out[i].scl == bus.scl) known = true;
        if (!known) out[list.count++] = bus;
    }
    return list.count;
}

void external_modules__i2c_bus_init(void) {
    external_config_entry_t entries[HAL_EXTERNAL_INSTANCES_MAX];
    size_t count = external_modules__config_list(entries, HAL_EXTERNAL_INSTANCES_MAX);
    for (size_t e = 0; e < count; ++e) {
        if (strcmp(entries[e].type, "i2cbus") != 0) continue;
        bruce_external_i2c_bus_t bus;
        if (!external_modules__i2c_bus_saved(entries[e].id, &bus)) continue;
        external_modules__i2c_register_bus(entries[e].id, bus.sda, bus.scl, bus.software);
    }
}

/* ---- I2C devices --------------------------------------------------------- */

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
    /* Bus pins are optional: a legacy profile without them stays on the board bus. */
    (void)external_modules__config_int(saved, "sda", &wiring.sda);
    (void)external_modules__config_int(saved, "scl", &wiring.scl);
    cJSON_Delete(saved);
    if (valid) *out = wiring;
    return valid;
}

bruce_result_t external_modules__i2c_save(const char *id, bruce_external_i2c_t type,
                                          const bruce_external_i2c_wiring_t *wiring) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_CONFIG);
    if (result != BRUCE_OK) return result;
    const external_i2c_profile_t *profile = external_i2c__profile(type);
    if (id == NULL || profile == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (wiring == NULL) return external_modules__config_set(id, NULL);
    if (wiring->address < profile->first_address || wiring->address > profile->last_address)
        return BRUCE_ERR_INVALID_ARGUMENT;
    if (!external_modules__i2c_bus_valid(wiring->sda, wiring->scl)) return BRUCE_ERR_INVALID_ARGUMENT;

    /* Reject clashing with a board device already at this address on the chosen bus. */
    const hal_device_t *bus = external_modules__i2c_find_bus(wiring->sda, wiring->scl);
    if (bus != NULL) {
        const hal_device_t *owner = hal__i2c_address_owner(bus, wiring->address);
        if (owner != NULL && owner != &s_devices[type]) {
            for (size_t i = 0; i < hal_board.device_count; ++i)
                if (hal_board.devices[i] == owner) return BRUCE_ERR_BUSY;
        }
    }

    cJSON *saved = cJSON_CreateObject();
    if (cJSON_AddStringToObject(saved, "type", profile->name) &&
        cJSON_AddNumberToObject(saved, "address", wiring->address) &&
        cJSON_AddNumberToObject(saved, "sda", wiring->sda) &&
        cJSON_AddNumberToObject(saved, "scl", wiring->scl))
        return external_modules__config_set(id, saved);
    cJSON_Delete(saved);
    return BRUCE_ERR_NO_MEMORY;
}

/* The board's external I2C bus: the registered board device named by the preset,
 * or a bus built lazily from the preset on boards where it is not a board device. */
static const hal_device_t *external_i2c__board_bus(const hal_wiring_preset_t *preset,
                                                   const bruce_external_i2c_wiring_t *wiring) {
    if (preset == NULL) return NULL;
    int sda = hal_pin_soc_gpio(hal__wiring_pin(preset, "sda"));
    int scl = hal_pin_soc_gpio(hal__wiring_pin(preset, "scl"));
    if (wiring->sda != sda || wiring->scl != scl) return NULL; /* not the board bus */
    if (preset->bus != NULL) return preset->bus;
    if (!hal_device_ready(&s_bus)) {
        s_bus = (hal_device_t){
            .name = "external_i2c", .driver = &hal_i2c_master_driver, .config = preset->config,
            .pins = preset->pins, .pin_count = preset->pin_count, .state = &s_bus_state,
        };
        if (hal__register_external(&s_bus) != BRUCE_OK) return NULL;
    }
    return &s_bus;
}

void external_modules__i2c_init(void) {
    const hal_wiring_preset_t *preset = hal__wiring_preset("i2c", 0);
    external_config_entry_t entries[HAL_EXTERNAL_INSTANCES_MAX];
    size_t count = external_modules__config_list(entries, HAL_EXTERNAL_INSTANCES_MAX);
    /* One instance of each I2C type registers (addressed by its fixed HAL name). */
    for (size_t e = 0; e < count; ++e) {
        size_t i = 0;
        bool found = false;
        for (size_t t = 0; t < sizeof(s_profiles) / sizeof(s_profiles[0]); ++t)
            if (strcmp(entries[e].type, s_profiles[t].name) == 0) { i = t; found = true; }
        bruce_external_i2c_wiring_t wiring;
        if (!found || hal_device_find(s_profiles[i].name) != NULL ||
            !external_modules__i2c_saved(entries[e].id, (bruce_external_i2c_t)i, &wiring)) continue;
        /* Resolve the bus the device picked: a registered bus on its SDA/SCL, else
         * the board's external bus (which it falls back to by matching its pins). */
        const hal_device_t *bus = external_modules__i2c_find_bus(wiring.sda, wiring.scl);
        if (bus == NULL) bus = external_i2c__board_bus(preset, &wiring);
        if (bus == NULL) continue;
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
    if (type == BRUCE_EXTERNAL_I2C) return hal_i2c_bus_probe(device->bus, device->address, 100);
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
