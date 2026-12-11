#include "core_sdk/coprocessor.h"

#include "core/process/process.h"
#include "core_sdk/permission.h"
#include "core_sdk/process.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hal/hal_coprocessor.h"

/* One process at a time holds the coprocessor's ROM loader. */
static StaticSemaphore_t s_mutex_storage;
static SemaphoreHandle_t s_mutex;
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_claimed;
static bruce_process_id_t s_owner = BRUCE_PROCESS_ID_INVALID;
static bruce_resource_id_t s_resource = BRUCE_RESOURCE_ID_INVALID;

static void coprocessor__lock(void) {
    if (s_mutex == NULL) {
        portENTER_CRITICAL(&s_init_mux);
        if (s_mutex == NULL) s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_storage);
        portEXIT_CRITICAL(&s_init_mux);
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
}

static void coprocessor__unlock(void) { xSemaphoreGive(s_mutex); }

static const hal_device_t *coprocessor__device(void) { return hal_device_find("coprocessor"); }

static void coprocessor__end_locked(void) {
    hal_coprocessor_loader_end(coprocessor__device());
    s_claimed = false;
    s_owner = BRUCE_PROCESS_ID_INVALID;
    s_resource = BRUCE_RESOURCE_ID_INVALID;
}

/* The owner ended without coprocessor__release(). */
static void coprocessor__cleanup(void *context) {
    (void)context;
    coprocessor__lock();
    if (s_claimed) coprocessor__end_locked();
    coprocessor__unlock();
}

/* Locked, and the caller is the owner, or an error. */
static bruce_result_t coprocessor__enter(void) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_COPROCESSOR);
    if (permission != BRUCE_OK) return permission;
    coprocessor__lock();
    if (!s_claimed) {
        coprocessor__unlock();
        return BRUCE_ERR_INVALID_STATE;
    }
    if (s_owner != process__current_id()) {
        coprocessor__unlock();
        return BRUCE_ERR_PERMISSION;
    }
    return BRUCE_OK;
}

bruce_result_t coprocessor__claim(void) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_COPROCESSOR);
    if (result != BRUCE_OK) return result;
    const hal_device_t *device = coprocessor__device();
    if (device == NULL || !hal_device_ready(device)) return BRUCE_ERR_NOT_FOUND;

    coprocessor__lock();
    if (s_claimed) {
        coprocessor__unlock();
        return BRUCE_ERR_BUSY;
    }
    result = hal_coprocessor_loader_begin(device);
    if (result != BRUCE_OK) {
        coprocessor__unlock();
        return result == BRUCE_ERR_NOT_FOUND ? BRUCE_ERR_UNSUPPORTED : result;
    }
    s_claimed = true;
    s_owner = process__current_id();
    coprocessor__unlock();

    bruce_resource_id_t resource = process_registry__resource_register(coprocessor__cleanup, NULL);
    if (resource == BRUCE_RESOURCE_ID_INVALID) {
        coprocessor__cleanup(NULL);
        return BRUCE_ERR_RESOURCE_LIMIT;
    }
    coprocessor__lock();
    s_resource = resource;
    coprocessor__unlock();
    return BRUCE_OK;
}

bruce_result_t coprocessor__release(void) {
    bruce_result_t result = coprocessor__enter();
    if (result != BRUCE_OK) return result;
    bruce_resource_id_t resource = s_resource;
    coprocessor__end_locked();
    coprocessor__unlock();
    return resource != BRUCE_RESOURCE_ID_INVALID ? process_registry__resource_release(resource) : BRUCE_OK;
}

bool coprocessor__has_boot_pin(void) { return hal_coprocessor_has_boot_pin(coprocessor__device()); }

bruce_result_t coprocessor__reset(bool download) {
    bruce_result_t result = coprocessor__enter();
    if (result != BRUCE_OK) return result;
    result = hal_coprocessor_reset(coprocessor__device(), download);
    coprocessor__unlock();
    return result;
}

bruce_result_t coprocessor__sdio_init(void) {
    bruce_result_t result = coprocessor__enter();
    if (result != BRUCE_OK) return result;
    result = hal_coprocessor_sdio_card_init(coprocessor__device());
    coprocessor__unlock();
    return result;
}

bruce_result_t coprocessor__sdio_read(uint8_t function, uint32_t address, void *data, size_t size) {
    if (data == NULL || size == 0) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t result = coprocessor__enter();
    if (result != BRUCE_OK) return result;
    result = hal_coprocessor_sdio_read(coprocessor__device(), function, address, data, size);
    coprocessor__unlock();
    return result;
}

bruce_result_t coprocessor__sdio_write(uint8_t function, uint32_t address, const void *data, size_t size) {
    if (data == NULL || size == 0) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t result = coprocessor__enter();
    if (result != BRUCE_OK) return result;
    result = hal_coprocessor_sdio_write(coprocessor__device(), function, address, data, size);
    coprocessor__unlock();
    return result;
}
