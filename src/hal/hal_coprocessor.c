#include "hal_coprocessor.h"

static const hal_coprocessor_api_t *hal_coprocessor__api(const hal_device_t *device) {
    if (!hal_device_ready(device) || device->driver->class_id != HAL_CLASS_COPROCESSOR) return NULL;
    return device->driver->api; /* NULL: no ROM loader access. */
}

bruce_result_t hal_coprocessor_loader_begin(const hal_device_t *device) {
    const hal_coprocessor_api_t *api = hal_coprocessor__api(device);
    return api != NULL ? api->loader_begin(device) : BRUCE_ERR_NOT_FOUND;
}

void hal_coprocessor_loader_end(const hal_device_t *device) {
    const hal_coprocessor_api_t *api = hal_coprocessor__api(device);
    if (api != NULL) api->loader_end(device);
}

bruce_result_t hal_coprocessor_reset(const hal_device_t *device, bool download) {
    const hal_coprocessor_api_t *api = hal_coprocessor__api(device);
    return api != NULL ? api->reset(device, download) : BRUCE_ERR_NOT_FOUND;
}

bool hal_coprocessor_has_boot_pin(const hal_device_t *device) {
    return hal_coprocessor__api(device) != NULL && hal_device_pin(device, "boot") != NULL;
}

bruce_result_t hal_coprocessor_sdio_card_init(const hal_device_t *device) {
    const hal_coprocessor_api_t *api = hal_coprocessor__api(device);
    return api != NULL ? api->sdio_card_init(device) : BRUCE_ERR_NOT_FOUND;
}

bruce_result_t hal_coprocessor_sdio_read(const hal_device_t *device, uint8_t function, uint32_t address,
                                         void *data, size_t size) {
    const hal_coprocessor_api_t *api = hal_coprocessor__api(device);
    return api != NULL ? api->sdio_read(device, function, address, data, size) : BRUCE_ERR_NOT_FOUND;
}

bruce_result_t hal_coprocessor_sdio_write(const hal_device_t *device, uint8_t function, uint32_t address,
                                          const void *data, size_t size) {
    const hal_coprocessor_api_t *api = hal_coprocessor__api(device);
    return api != NULL ? api->sdio_write(device, function, address, data, size) : BRUCE_ERR_NOT_FOUND;
}
