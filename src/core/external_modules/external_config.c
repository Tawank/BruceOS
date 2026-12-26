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

static bool external_config__is_i2c(const char *id) {
    return strcmp(id, "i2c") == 0 || strcmp(id, "xl9555") == 0 || strcmp(id, "aw9523") == 0;
}

/* A connector running I2C shares its pins with other I2C profiles only. */
static size_t external_config__pins(const char *id, const cJSON *profile, int pins[2]) {
    const char *roles[2];
    if (strcmp(id, "gps") == 0 || strcmp(id, "uart") == 0 || strcmp(id, "ch9329") == 0) {
        roles[0] = "rx";
        roles[1] = "tx";
    } else if (strcmp(id, "radio") == 0 || strcmp(id, "spi") == 0) {
        roles[0] = "cs";
        roles[1] = strcmp(id, "radio") == 0 ? "control" : NULL;
    } else if (external_config__is_i2c(id)) {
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

static int external_config__uart(const char *id) {
    if (strcmp(id, "gps") != 0 && strcmp(id, "uart") != 0 && strcmp(id, "ch9329") != 0) return -1;
    const hal_wiring_preset_t *preset = hal__wiring_preset(id, 0);
    if (preset == NULL) preset = hal__wiring_preset("gps", 0);
    const hal_uart_config_t *uart = preset != NULL ? preset->config : NULL;
    return uart != NULL ? (int)uart->port : -1;
}

static bool external_config__conflict(const cJSON *devices, const char *id, const cJSON *profile) {
    int pins[2];
    size_t count = external_config__pins(id, profile, pins);
    int uart = external_config__uart(id);
    const cJSON *other;
    cJSON_ArrayForEach(other, devices) {
        if (strcmp(id, other->string) == 0) continue;
        if (uart >= 0 && uart == external_config__uart(other->string)) return true;
        if (external_config__is_i2c(id) && external_config__is_i2c(other->string)) {
            int address, other_address;
            if (external_modules__config_int(profile, "address", &address) &&
                external_modules__config_int(other, "address", &other_address) && address == other_address)
                return true;
            continue;
        }
        int other_pins[2];
        size_t other_count = external_config__pins(other->string, other, other_pins);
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

cJSON *external_modules__config_uart(const char *type, int rx, int tx, int baud) {
    cJSON *profile = cJSON_CreateObject();
    if (cJSON_AddStringToObject(profile, "type", type) && cJSON_AddNumberToObject(profile, "rx", rx) &&
        cJSON_AddNumberToObject(profile, "tx", tx) && cJSON_AddNumberToObject(profile, "baud", baud)) return profile;
    cJSON_Delete(profile);
    return NULL;
}

cJSON *external_modules__config_radio(const char *type, int cs, int control) {
    cJSON *profile = cJSON_CreateObject();
    if (cJSON_AddStringToObject(profile, "type", type) && cJSON_AddNumberToObject(profile, "cs", cs) &&
        cJSON_AddNumberToObject(profile, "control", control)) return profile;
    cJSON_Delete(profile);
    return NULL;
}

void external_modules__config_init(void) {
    s_lock = xSemaphoreCreateMutexStatic(&s_lock_storage);
}
