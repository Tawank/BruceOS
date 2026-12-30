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

/* Backing storage for radios registered at boot. CC1101 radios are enumerated by
 * class (core/rf), so several may be active, each under its own instance id as its
 * HAL name; NRF24 is addressed by the fixed name "nrf24", so only one is active. */
#define EXTERNAL_RADIO_SLOTS 4
typedef struct {
    char name[BRUCE_EXTERNAL_ID_SIZE];
    hal_pin_map_t pins[2];
    hal_device_state_t state;
    hal_device_t device;
    bool used;
} external_radio_slot_t;
static external_radio_slot_t s_slots[EXTERNAL_RADIO_SLOTS];

static bool external_modules__radio_valid(bruce_external_radio_t radio) {
    return radio == BRUCE_EXTERNAL_CC1101 || radio == BRUCE_EXTERNAL_NRF24;
}

/* HAL device name for a radio instance: unique per CC1101, fixed for NRF24. */
static const char *external_modules__radio_name(const char *id, bruce_external_radio_t radio) {
    return radio == BRUCE_EXTERNAL_NRF24 ? "nrf24" : id;
}

/* The SPI bus of a built-in radio, with that radio's own wiring as the defaults.
 * Lets an external radio be added on a board that wires its radio directly, with
 * no dedicated "spi-radio" preset -- the extra radio shares the bus, new CS/control. */
static const hal_device_t *external_modules__radio_builtin_bus(bruce_radio_wiring_t *out) {
    const bruce_external_radio_t radios[] = {BRUCE_EXTERNAL_CC1101, BRUCE_EXTERNAL_NRF24};
    for (size_t i = 0; i < sizeof(radios) / sizeof(radios[0]); ++i) {
        bruce_radio_wiring_t wiring;
        if (!external_modules__radio_builtin_wiring(radios[i], &wiring) || wiring.sck < 0) continue;
        const hal_device_t *device = hal_device_find(s_names[radios[i]]);
        if (device != NULL && device->bus != NULL && device->bus->driver == &hal_spi_master_driver) {
            if (out != NULL) *out = wiring;
            return device->bus;
        }
    }
    return NULL;
}

static const hal_device_t *external_modules__radio_bus(bruce_radio_wiring_t *out) {
    const hal_wiring_preset_t *preset = hal__wiring_preset("spi-radio", 0);
    const hal_device_t *bus = preset != NULL ? preset->bus : NULL;
    if (hal_device_ready(bus) && bus->driver == &hal_spi_master_driver) {
        const hal_spi_master_config_t *spi = bus->config;
        int cs = hal_pin_soc_gpio(hal__wiring_pin(preset, "cs"));
        int control = hal_pin_soc_gpio(hal__wiring_pin(preset, "control"));
        if (cs >= 0 && control >= 0) {
            *out = (bruce_radio_wiring_t){spi->sck, spi->mosi, spi->miso, cs, control};
            return bus;
        }
    }
    return external_modules__radio_builtin_bus(out);
}

const char *external_modules__radio_preset(bruce_radio_wiring_t *out) {
    bruce_radio_wiring_t wiring;
    if (external_modules__radio_bus(&wiring) == NULL) return NULL;
    if (out != NULL) *out = wiring;
    const hal_wiring_preset_t *preset = hal__wiring_preset("spi-radio", 0);
    return preset != NULL ? preset->label : "Built-in SPI bus";
}

/* A radio carries its whole wiring: the SPI bus (sck/mosi/miso) plus cs and the
 * control line. Every pin must be a valid distinct GPIO; the control line must
 * also be an output for NRF24 (CE). */
static bool external_modules__radio_wiring_valid(bruce_external_radio_t radio,
                                                 const bruce_radio_wiring_t *w) {
    if (!GPIO_IS_VALID_OUTPUT_GPIO(w->sck) || !GPIO_IS_VALID_OUTPUT_GPIO(w->mosi) ||
        !GPIO_IS_VALID_GPIO(w->miso) || !GPIO_IS_VALID_OUTPUT_GPIO(w->cs) ||
        !GPIO_IS_VALID_GPIO(w->control))
        return false;
    if (radio == BRUCE_EXTERNAL_NRF24 && !GPIO_IS_VALID_OUTPUT_GPIO(w->control)) return false;
    const int pins[] = {w->sck, w->mosi, w->miso, w->cs, w->control};
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i)
        for (size_t j = i + 1; j < sizeof(pins) / sizeof(pins[0]); ++j)
            if (pins[i] == pins[j]) return false;
    return true;
}

bool external_modules__radio_wiring_saved(const char *id, bruce_external_radio_t *out_radio,
                                          bruce_radio_wiring_t *out) {
    if (id == NULL || out_radio == NULL || out == NULL) return false;
    bruce_radio_wiring_t board;
    bool have_board = external_modules__radio_bus(&board) != NULL;
    cJSON *profile = external_modules__config_get(id);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(profile, "type"));
    bruce_radio_wiring_t pins = {-1, -1, -1, -1, -1};
    bool valid = external_modules__config_int(profile, "cs", &pins.cs) &&
                 external_modules__config_int(profile, "control", &pins.control);
    /* Bus pins are stored per instance; a legacy profile without them uses the board bus. */
    if (!(external_modules__config_int(profile, "sck", &pins.sck) &&
          external_modules__config_int(profile, "mosi", &pins.mosi) &&
          external_modules__config_int(profile, "miso", &pins.miso))) {
        if (have_board) {
            pins.sck = board.sck;
            pins.mosi = board.mosi;
            pins.miso = board.miso;
        } else {
            valid = false;
        }
    }
    bruce_external_radio_t radio = BRUCE_EXTERNAL_RADIO_DISABLED;
    for (size_t i = 0; type != NULL && i < sizeof(s_names) / sizeof(s_names[0]); ++i) {
        if (strcmp(type, s_names[i]) == 0) radio = (bruce_external_radio_t)i;
    }
    cJSON_Delete(profile);
    if (!valid || !external_modules__radio_valid(radio) ||
        !external_modules__radio_wiring_valid(radio, &pins) ||
        external_modules__gpio_blocked(pins.cs) || external_modules__gpio_blocked(pins.control))
        return false;
    *out_radio = radio;
    *out = pins;
    return true;
}

bruce_result_t external_modules__radio_wiring_save(const char *id, bruce_external_radio_t radio,
                                                   const bruce_radio_wiring_t *wiring) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_CONFIG);
    if (permission != BRUCE_OK) return permission;
    if (id == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (wiring == NULL) return external_modules__config_set(id, NULL);
    if (!external_modules__radio_valid(radio) || !external_modules__radio_wiring_valid(radio, wiring))
        return BRUCE_ERR_INVALID_ARGUMENT;
    /* cs and the control line must be free; the bus pins may already belong to a
     * shared SPI bus, so they are only checked for conflicts when a new bus is set up. */
    if (external_modules__gpio_blocked(wiring->cs) || external_modules__gpio_blocked(wiring->control))
        return BRUCE_ERR_BUSY;
    cJSON *profile = external_modules__config_radio(
        s_names[radio], wiring->cs, wiring->control, wiring->sck, wiring->mosi, wiring->miso
    );
    return profile != NULL ? external_modules__config_set(id, profile) : BRUCE_ERR_NO_MEMORY;
}

static bool external_modules__radio_slot_owns(const hal_device_t *device) {
    for (size_t i = 0; i < EXTERNAL_RADIO_SLOTS; ++i) {
        if (s_slots[i].used && &s_slots[i].device == device) return true;
    }
    return false;
}

bruce_result_t external_modules__radio_status(const char *id, bruce_external_radio_t radio,
                                              bool *out_builtin) {
    if (id == NULL || !external_modules__radio_valid(radio) || out_builtin == NULL)
        return BRUCE_ERR_INVALID_ARGUMENT;
    const hal_device_t *device = hal_device_find(external_modules__radio_name(id, radio));
    *out_builtin = device != NULL && !external_modules__radio_slot_owns(device);
    if (!hal_device_ready(device)) return BRUCE_ERR_NOT_FOUND;
    if (radio == BRUCE_EXTERNAL_NRF24) {
        bool connected = false;
        bruce_result_t result = nrf24__probe(&connected);
        return result == BRUCE_OK && !connected ? BRUCE_ERR_NOT_FOUND : result;
    }
    return BRUCE_OK;
}

bool external_modules__radio_builtin(bruce_external_radio_t radio) {
    if (!external_modules__radio_valid(radio)) return false;
    const hal_device_t *device = hal_device_find(s_names[radio]);
    return device != NULL && !external_modules__radio_slot_owns(device);
}

bool external_modules__radio_builtin_wiring(bruce_external_radio_t radio, bruce_radio_wiring_t *out) {
    if (out == NULL || !external_modules__radio_valid(radio)) return false;
    const hal_device_t *device = hal_device_find(s_names[radio]);
    if (device == NULL || external_modules__radio_slot_owns(device)) return false;
    bruce_radio_wiring_t wiring = {-1, -1, -1, -1, -1};
    for (size_t i = 0; i < device->pin_count; ++i) {
        int gpio = hal_pin_soc_gpio(&device->pins[i].pin);
        const char *role = device->pins[i].role;
        if (role == NULL) continue;
        if (strcmp(role, "cs") == 0) wiring.cs = gpio;
        else if (strcmp(role, "gdo0") == 0 || strcmp(role, "ce") == 0) wiring.control = gpio;
    }
    if (device->bus != NULL && device->bus->driver == &hal_spi_master_driver) {
        const hal_spi_master_config_t *spi = device->bus->config;
        wiring.sck = spi->sck;
        wiring.mosi = spi->mosi;
        wiring.miso = spi->miso;
    }
    *out = wiring;
    return true;
}

/* An SPI bus set up by extmod (not the board) so radios can be wired to pins the
 * board did not pre-assign. One per distinct pin set, on a free SPI host. */
typedef struct {
    hal_spi_master_config_t config;
    hal_device_state_t state;
    hal_device_t device;
    char name[BRUCE_EXTERNAL_ID_SIZE];
    bool used;
} external_bus_t;
static external_bus_t s_buses[EXTERNAL_RADIO_SLOTS];

typedef struct {
    int sck, mosi, miso;
    uint8_t host;
    const hal_device_t *match; /* bus with the same pins */
    bool host_used;            /* any bus already on `host` */
} external_bus_scan_t;

/* Either SPI bus kind carries a hal_spi_master_config_t and is picked the same way. */
static bool external_modules__is_spi_bus(const hal_device_t *device) {
    return device != NULL && device->config != NULL &&
           (device->driver == &hal_spi_master_driver || device->driver == &hal_soft_spi_driver);
}

static void external_modules__spi_bus_scan(const hal_device_t *device, void *context) {
    external_bus_scan_t *scan = context;
    if (!external_modules__is_spi_bus(device)) return;
    const hal_spi_master_config_t *cfg = device->config;
    if (cfg->sck == scan->sck && cfg->mosi == scan->mosi && cfg->miso == scan->miso) scan->match = device;
    if (cfg->host == scan->host) scan->host_used = true;
}

/* A registered SPI bus wired to these pins, board or extmod; NULL if none. */
const hal_device_t *external_modules__spi_find_bus(int sck, int mosi, int miso) {
    external_bus_scan_t scan = {.sck = sck, .mosi = mosi, .miso = miso};
    hal__for_each(external_modules__spi_bus_scan, &scan);
    return scan.match;
}

typedef struct {
    int gpio;
    const char *name; /* The owning bus's HAL name (stable), or NULL. */
} external_spi_pin_owner_t;

static void external_modules__spi_pin_scan(const hal_device_t *device, void *context) {
    external_spi_pin_owner_t *query = context;
    if (query->name != NULL || !external_modules__is_spi_bus(device)) return;
    const hal_spi_master_config_t *cfg = device->config;
    if (cfg->sck == query->gpio || cfg->mosi == query->gpio || (cfg->miso >= 0 && cfg->miso == query->gpio))
        query->name = device->name;
}

/* The SPI bus (board or extmod) whose SCK/MOSI/MISO is `gpio`, by name; NULL if
 * none. A bus holds its pins in its SPI config, not as HAL pins, so hal__pin_owner
 * misses them -- this lets the GPIO list still show them as taken. */
const char *external_modules__spi_pin_owner(int gpio) {
    if (gpio < 0) return NULL;
    external_spi_pin_owner_t query = {.gpio = gpio, .name = NULL};
    hal__for_each(external_modules__spi_pin_scan, &query);
    return query.name;
}

static bool external_modules__spi_bus_valid(int sck, int mosi, int miso) {
    if (!GPIO_IS_VALID_OUTPUT_GPIO(sck) || !GPIO_IS_VALID_OUTPUT_GPIO(mosi) || !GPIO_IS_VALID_GPIO(miso))
        return false;
    return sck != mosi && sck != miso && mosi != miso;
}

/* No hardware host: a software bus's config.host never matches SPI2/SPI3. */
#define EXTERNAL_SPI_SOFT_HOST 0xFF

/* Register an extmod SPI bus wired to these pins, named by its instance id; reuse a
 * bus already on them (board or extmod). A hardware bus takes a free SPI host (NULL
 * when none is free); a software bus is bit-banged and needs no host. */
static const hal_device_t *external_modules__spi_register_bus(const char *id, int sck, int mosi, int miso,
                                                              bool software) {
    static const uint8_t hosts[] = {SPI2_HOST, SPI3_HOST};
    const hal_device_t *match = external_modules__spi_find_bus(sck, mosi, miso);
    if (match != NULL) return match;
    for (size_t b = 0; b < EXTERNAL_RADIO_SLOTS; ++b) {
        if (s_buses[b].used) continue;
        external_bus_t *s = &s_buses[b];
        if (software) {
            s->config = (hal_spi_master_config_t){
                .host = EXTERNAL_SPI_SOFT_HOST, .sck = sck, .mosi = mosi, .miso = miso
            };
            strlcpy(s->name, id, sizeof(s->name));
            s->device = (hal_device_t){
                .name = s->name, .driver = &hal_soft_spi_driver, .config = &s->config, .state = &s->state
            };
            if (hal__register_external(&s->device) == BRUCE_OK) {
                s->used = true;
                return &s->device;
            }
            return NULL;
        }
        for (size_t h = 0; h < sizeof(hosts) / sizeof(hosts[0]); ++h) {
            external_bus_scan_t scan = {.sck = sck, .mosi = mosi, .miso = miso, .host = hosts[h]};
            hal__for_each(external_modules__spi_bus_scan, &scan);
            if (scan.host_used) continue; /* host taken by the board (display, SD...) */
            s->config = (hal_spi_master_config_t){
                .host = hosts[h], .sck = sck, .mosi = mosi, .miso = miso, .max_transfer = 4096
            };
            strlcpy(s->name, id, sizeof(s->name));
            s->device = (hal_device_t){
                .name = s->name, .driver = &hal_spi_master_driver, .config = &s->config, .state = &s->state
            };
            if (hal__register_external(&s->device) == BRUCE_OK) {
                s->used = true;
                return &s->device;
            }
        }
        break; /* a free slot that could not be set up on any host: no bus available */
    }
    return NULL;
}

bool external_modules__spi_bus_saved(const char *id, bruce_external_spi_bus_t *out) {
    if (id == NULL || out == NULL) return false;
    cJSON *profile = external_modules__config_get(id);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(profile, "type"));
    bruce_external_spi_bus_t bus = {0};
    bool valid = type != NULL && strcmp(type, "spibus") == 0 &&
                 external_modules__config_int(profile, "sck", &bus.sck) &&
                 external_modules__config_int(profile, "mosi", &bus.mosi) &&
                 external_modules__config_int(profile, "miso", &bus.miso);
    int software = 0;
    (void)external_modules__config_int(profile, "soft", &software); /* Absent: hardware. */
    bus.software = software != 0;
    cJSON_Delete(profile);
    if (!valid || !external_modules__spi_bus_valid(bus.sck, bus.mosi, bus.miso)) return false;
    strlcpy(bus.name, id, sizeof(bus.name));
    *out = bus;
    return true;
}

bruce_result_t external_modules__spi_bus_save(const char *id, const bruce_external_spi_bus_t *wiring) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_CONFIG);
    if (permission != BRUCE_OK) return permission;
    if (id == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (wiring == NULL) return external_modules__config_set(id, NULL);
    if (!external_modules__spi_bus_valid(wiring->sck, wiring->mosi, wiring->miso))
        return BRUCE_ERR_INVALID_ARGUMENT;
    cJSON *profile = cJSON_CreateObject();
    if (cJSON_AddStringToObject(profile, "type", "spibus") &&
        cJSON_AddNumberToObject(profile, "sck", wiring->sck) &&
        cJSON_AddNumberToObject(profile, "mosi", wiring->mosi) &&
        cJSON_AddNumberToObject(profile, "miso", wiring->miso) &&
        cJSON_AddNumberToObject(profile, "soft", wiring->software ? 1 : 0))
        return external_modules__config_set(id, profile);
    cJSON_Delete(profile);
    return BRUCE_ERR_NO_MEMORY;
}

typedef struct {
    bruce_external_spi_bus_t *out;
    size_t capacity;
    size_t count;
} external_bus_list_t;

static void external_modules__spi_bus_add(const hal_device_t *device, void *context) {
    external_bus_list_t *list = context;
    if (!external_modules__is_spi_bus(device) || list->count >= list->capacity) return;
    const hal_spi_master_config_t *cfg = device->config;
    for (size_t i = 0; i < list->count; ++i)
        if (list->out[i].sck == cfg->sck && list->out[i].mosi == cfg->mosi && list->out[i].miso == cfg->miso)
            return;
    bool from_extmod = false;
    for (size_t b = 0; b < EXTERNAL_RADIO_SLOTS; ++b)
        if (s_buses[b].used && &s_buses[b].device == device) from_extmod = true;
    bruce_external_spi_bus_t *slot = &list->out[list->count++];
    strlcpy(slot->name, device->name != NULL ? device->name : "spi", sizeof(slot->name));
    slot->sck = cfg->sck;
    slot->mosi = cfg->mosi;
    slot->miso = cfg->miso;
    slot->from_board = !from_extmod;
    slot->software = device->driver == &hal_soft_spi_driver;
}

size_t external_modules__spi_buses(bruce_external_spi_bus_t *out, size_t capacity) {
    if (out == NULL || capacity == 0) return 0;
    external_bus_list_t list = {.out = out, .capacity = capacity};
    hal__for_each(external_modules__spi_bus_add, &list);
    /* Include extmod buses saved but not yet registered (e.g. added since boot). */
    external_config_entry_t entries[HAL_EXTERNAL_INSTANCES_MAX];
    size_t count = external_modules__config_list(entries, HAL_EXTERNAL_INSTANCES_MAX);
    for (size_t e = 0; e < count && list.count < capacity; ++e) {
        if (strcmp(entries[e].type, "spibus") != 0) continue;
        bruce_external_spi_bus_t bus;
        if (!external_modules__spi_bus_saved(entries[e].id, &bus)) continue;
        bool known = false;
        for (size_t i = 0; i < list.count; ++i)
            if (out[i].sck == bus.sck && out[i].mosi == bus.mosi && out[i].miso == bus.miso) known = true;
        if (!known) out[list.count++] = bus;
    }
    return list.count;
}

void external_modules__spi_bus_init(void) {
    external_config_entry_t entries[HAL_EXTERNAL_INSTANCES_MAX];
    size_t count = external_modules__config_list(entries, HAL_EXTERNAL_INSTANCES_MAX);
    for (size_t e = 0; e < count; ++e) {
        if (strcmp(entries[e].type, "spibus") != 0) continue;
        bruce_external_spi_bus_t bus;
        if (!external_modules__spi_bus_saved(entries[e].id, &bus)) continue;
        external_modules__spi_register_bus(entries[e].id, bus.sck, bus.mosi, bus.miso, bus.software);
    }
}

void external_modules__radio_init(void) {
    external_config_entry_t entries[HAL_EXTERNAL_INSTANCES_MAX];
    size_t count = external_modules__config_list(entries, HAL_EXTERNAL_INSTANCES_MAX);
    size_t slot = 0;
    for (size_t e = 0; e < count && slot < EXTERNAL_RADIO_SLOTS; ++e) {
        if (strcmp(entries[e].type, "cc1101") != 0 && strcmp(entries[e].type, "nrf24") != 0) continue;
        bruce_external_radio_t radio;
        bruce_radio_wiring_t wiring;
        if (!external_modules__radio_wiring_saved(entries[e].id, &radio, &wiring)) continue;
        const char *name = external_modules__radio_name(entries[e].id, radio);
        if (hal_device_find(name) != NULL) continue; /* name already taken (board or earlier instance) */
        const hal_device_t *bus = external_modules__spi_find_bus(wiring.sck, wiring.mosi, wiring.miso);
        if (bus == NULL) continue; /* the picked bus is not registered (board/extmod) */
        external_radio_slot_t *s = &s_slots[slot];
        strlcpy(s->name, name, sizeof(s->name));
        s->pins[0] = (hal_pin_map_t){.role = "cs", .pin = HAL_SOC_PIN_LOW(wiring.cs)};
        s->pins[1] = (hal_pin_map_t){.role = radio == BRUCE_EXTERNAL_CC1101 ? "gdo0" : "ce",
                                     .pin = HAL_SOC_PIN(wiring.control)};
        s->device = (hal_device_t){.name = s->name, .driver = s_drivers[radio], .bus = bus,
                                   .pins = s->pins, .pin_count = 2, .optional = true, .state = &s->state};
        if (hal__register_external(&s->device) == BRUCE_OK) {
            s->used = true;
            ++slot;
        }
    }
}
