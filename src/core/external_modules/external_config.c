#include "external_modules.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "core/storage/storage.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifndef BRUCE_HAL_BOARD_ID
#define BRUCE_HAL_BOARD_ID ""
#endif

#define EXTERNAL_CONFIG "/config/external-modules.conf"

static StaticSemaphore_t s_lock_storage;
static SemaphoreHandle_t s_lock;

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

bruce_result_t external_modules__config_set(const char *id, cJSON *profile) {
    if (s_lock == NULL) {
        cJSON_Delete(profile);
        return BRUCE_ERR_NOT_INITIALIZED;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON *root = external_config__load();
    cJSON *devices = cJSON_GetObjectItemCaseSensitive(root, "devices");
    bruce_result_t result = BRUCE_ERR_IO;
    if (devices != NULL) {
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

cJSON *external_modules__config_gps(int rx, int tx, int baud) {
    cJSON *profile = cJSON_CreateObject();
    if (cJSON_AddStringToObject(profile, "type", "gps") && cJSON_AddNumberToObject(profile, "rx", rx) &&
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
