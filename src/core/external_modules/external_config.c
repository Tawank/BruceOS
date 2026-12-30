#include "external_modules.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "core/storage/storage.h"
#include "hal/hal_uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifndef BRUCE_HAL_BOARD_ID
#define BRUCE_HAL_BOARD_ID ""
#endif

#define EXTERNAL_CONFIG "/config/external-modules.conf"

static StaticSemaphore_t s_lock_storage;
static SemaphoreHandle_t s_lock;
static int s_i2c_pins[] = {-1, -1};

void external_modules__config_i2c_pins(int sda, int scl) {
    s_i2c_pins[0] = sda;
    s_i2c_pins[1] = scl;
}

static cJSON *external_config__load(void) {
    char *text;
    size_t size;
    if (storage__read_file(EXTERNAL_CONFIG, &text, &size)) {
        cJSON *root = cJSON_ParseWithLengthOpts(text, size + 1, NULL, true);
        free(text);
        const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
        const cJSON *board = cJSON_GetObjectItemCaseSensitive(root, "board");
        const cJSON *devices = cJSON_GetObjectItemCaseSensitive(root, "devices");
        if (cJSON_IsNumber(version) && version->valuedouble == 1 && cJSON_IsString(board) &&
            strcmp(board->valuestring, BRUCE_HAL_BOARD_ID) == 0 && cJSON_IsObject(devices)) return root;
        cJSON_Delete(root);
        return NULL;
    }
    if (storage__exists_internal(EXTERNAL_CONFIG)) return NULL;
    cJSON *root = cJSON_CreateObject();
    if (cJSON_AddNumberToObject(root, "version", 1) != NULL &&
        cJSON_AddStringToObject(root, "board", BRUCE_HAL_BOARD_ID) != NULL &&
        cJSON_AddObjectToObject(root, "devices") != NULL) return root;
    cJSON_Delete(root);
    return NULL;
}

static bool external_config__write(const cJSON *root) {
    char *text = cJSON_Print(root);
    if (text == NULL) return false;
    bool ok = storage__write_file_atomic(EXTERNAL_CONFIG, text, strlen(text));
    cJSON_free(text);
    return ok;
}

bool external_modules__config_int(const cJSON *profile, const char *key, int *out) {
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(profile, key);
    if (!cJSON_IsNumber(value) || value->valuedouble < INT_MIN || value->valuedouble > INT_MAX ||
        value->valuedouble != value->valueint) return false;
    *out = value->valueint;
    return true;
}

cJSON *external_modules__config_get(const char *id) {
    if (s_lock == NULL) return NULL;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *root = external_config__load();
    const cJSON *devices = cJSON_GetObjectItemCaseSensitive(root, "devices");
    const cJSON *profile = cJSON_GetObjectItemCaseSensitive(devices, id);
    cJSON *copy = cJSON_IsObject(profile) ? cJSON_Duplicate(profile, true) : NULL;
    cJSON_Delete(root);
    xSemaphoreGive(s_lock);
    return copy;
}

/* The device kind of a stored profile, used to interpret its wiring and to
 * detect conflicts. Profiles are keyed by an opaque instance id, so the kind
 * comes from the "type" field; a legacy entry falls back to its key. */
static const char *external_config__type(const char *id, const cJSON *profile) {
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(profile, "type"));
    return type != NULL ? type : id;
}

static bool external_config__is_i2c(const char *type) {
    return strcmp(type, "i2c") == 0 || strcmp(type, "xl9555") == 0 || strcmp(type, "aw9523") == 0;
}

static bool external_config__is_radio(const char *type) {
    return strcmp(type, "cc1101") == 0 || strcmp(type, "nrf24") == 0 || strcmp(type, "radio") == 0;
}

/* A connector running I2C shares its pins with other I2C profiles only. */
static size_t external_config__pins(const char *type, const cJSON *profile, int pins[2]) {
    const char *roles[2];
    if (strcmp(type, "gps") == 0 || strcmp(type, "uart") == 0 || strcmp(type, "ch9329") == 0) {
        roles[0] = "rx";
        roles[1] = "tx";
    } else if (external_config__is_radio(type) || strcmp(type, "spi") == 0) {
        roles[0] = "cs";
        roles[1] = external_config__is_radio(type) ? "control" : NULL;
    } else if (external_config__is_i2c(type)) {
        /* The device's own bus pins when it picked one, else the board bus. */
        int sda, scl;
        if (external_modules__config_int(profile, "sda", &sda) &&
            external_modules__config_int(profile, "scl", &scl)) {
            pins[0] = sda;
            pins[1] = scl;
            return 2;
        }
        if (s_i2c_pins[0] < 0 || s_i2c_pins[1] < 0) return 0;
        pins[0] = s_i2c_pins[0];
        pins[1] = s_i2c_pins[1];
        return 2;
    } else {
        return 0;
    }
    size_t count = 0;
    for (size_t i = 0; i < 2 && roles[i] != NULL; ++i) {
        int pin;
        if (external_modules__config_int(profile, roles[i], &pin) && pin >= 0) pins[count++] = pin;
    }
    return count;
}

static bool external_config__conflict(const cJSON *devices, const char *id, const cJSON *profile) {
    const char *type = external_config__type(id, profile);
    int pins[2];
    size_t count = external_config__pins(type, profile, pins);
    const cJSON *other;
    cJSON_ArrayForEach(other, devices) {
        if (strcmp(id, other->string) == 0) continue;
        const char *other_type = external_config__type(other->string, other);
        /* UART controllers are no longer a conflict: each active UART-family
         * device is assigned a free controller at init. Only shared pins clash. */
        if (external_config__is_i2c(type) && external_config__is_i2c(other_type)) {
            /* Two I2C devices clash only at the same address on the same bus. */
            int address, other_address;
            bool same_address = external_modules__config_int(profile, "address", &address) &&
                                external_modules__config_int(other, "address", &other_address) &&
                                address == other_address;
            int other_pins[2];
            size_t other_count = external_config__pins(other_type, other, other_pins);
            bool same_bus = count == 2 && other_count == 2 && pins[0] == other_pins[0] &&
                            pins[1] == other_pins[1];
            if (same_address && same_bus) return true;
            continue;
        }
        int other_pins[2];
        size_t other_count = external_config__pins(other_type, other, other_pins);
        for (size_t i = 0; i < count; ++i) {
            for (size_t j = 0; j < other_count; ++j) {
                if (pins[i] == other_pins[j]) return true;
            }
        }
    }
    return false;
}

bruce_result_t external_modules__config_set(const char *id, cJSON *profile) {
    if (s_lock == NULL) {
        cJSON_Delete(profile);
        return BRUCE_ERR_NOT_INITIALIZED;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *root = external_config__load();
    cJSON *devices = cJSON_GetObjectItemCaseSensitive(root, "devices");
    bruce_result_t result = BRUCE_ERR_IO;
    if (profile != NULL && external_config__conflict(devices, id, profile)) {
        result = BRUCE_ERR_BUSY;
    } else if (devices != NULL) {
        cJSON_DeleteItemFromObjectCaseSensitive(devices, id);
        if (profile == NULL || cJSON_AddItemToObject(devices, id, profile)) {
            profile = NULL;
            if (external_config__write(root)) result = BRUCE_OK;
        }
    }
    cJSON_Delete(profile);
    cJSON_Delete(root);
    xSemaphoreGive(s_lock);
    return result;
}

size_t external_modules__config_list(external_config_entry_t *out, size_t capacity) {
    if (out == NULL || s_lock == NULL) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *root = external_config__load();
    const cJSON *devices = cJSON_GetObjectItemCaseSensitive(root, "devices");
    size_t count = 0;
    const cJSON *profile;
    cJSON_ArrayForEach(profile, devices) {
        if (count >= capacity) break;
        snprintf(out[count].id, sizeof(out[count].id), "%s", profile->string);
        snprintf(out[count].type, sizeof(out[count].type), "%s",
                 external_config__type(profile->string, profile));
        ++count;
    }
    cJSON_Delete(root);
    xSemaphoreGive(s_lock);
    return count;
}

void external_modules__config_new_id(const char *type, char *out, size_t size) {
    if (out == NULL || size == 0) return;
    out[0] = '\0';
    if (type == NULL || s_lock == NULL) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *root = external_config__load();
    const cJSON *devices = cJSON_GetObjectItemCaseSensitive(root, "devices");
    for (int suffix = 1; suffix < 100; ++suffix) {
        if (suffix == 1) snprintf(out, size, "%s", type);
        else snprintf(out, size, "%s-%d", type, suffix);
        if (!cJSON_HasObjectItem(devices, out)) break;
    }
    cJSON_Delete(root);
    xSemaphoreGive(s_lock);
}

_Static_assert(BRUCE_EXTERNAL_ID_MAX == BRUCE_EXTERNAL_ID_SIZE, "instance id sizes must match");

size_t external_modules__instances(bruce_external_instance_t *out, size_t capacity) {
    if (out == NULL) return 0;
    external_config_entry_t entries[HAL_EXTERNAL_INSTANCES_MAX];
    size_t cap = capacity < HAL_EXTERNAL_INSTANCES_MAX ? capacity : HAL_EXTERNAL_INSTANCES_MAX;
    size_t count = external_modules__config_list(entries, cap);
    for (size_t i = 0; i < count; ++i) {
        strlcpy(out[i].id, entries[i].id, sizeof(out[i].id));
        strlcpy(out[i].type, entries[i].type, sizeof(out[i].type));
    }
    return count;
}

void external_modules__new_id(const char *type, char *out, size_t size) {
    external_modules__config_new_id(type, out, size);
}

cJSON *external_modules__config_uart(const char *type, int rx, int tx, int baud) {
    cJSON *profile = cJSON_CreateObject();
    if (cJSON_AddStringToObject(profile, "type", type) && cJSON_AddNumberToObject(profile, "rx", rx) &&
        cJSON_AddNumberToObject(profile, "tx", tx) && cJSON_AddNumberToObject(profile, "baud", baud)) return profile;
    cJSON_Delete(profile);
    return NULL;
}

cJSON *external_modules__config_radio(const char *type, int cs, int control, int sck, int mosi, int miso) {
    cJSON *profile = cJSON_CreateObject();
    if (cJSON_AddStringToObject(profile, "type", type) && cJSON_AddNumberToObject(profile, "cs", cs) &&
        cJSON_AddNumberToObject(profile, "control", control) &&
        cJSON_AddNumberToObject(profile, "sck", sck) && cJSON_AddNumberToObject(profile, "mosi", mosi) &&
        cJSON_AddNumberToObject(profile, "miso", miso))
        return profile;
    cJSON_Delete(profile);
    return NULL;
}

void external_modules__config_init(void) {
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_storage);
}
