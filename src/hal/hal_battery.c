#include "hal_battery.h"

#define HAL_BATTERY__EMPTY_MV 3300
#define HAL_BATTERY__FULL_MV 4150

bruce_result_t hal_battery_read(const hal_device_t *device, hal_battery_reading_t *out) {
    if (!hal_device_ready(device) || device->driver->class_id != HAL_CLASS_BATTERY) return BRUCE_ERR_NOT_FOUND;
    if (out == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    const hal_battery_api_t *api = device->driver->api;
    return api->read(device, out);
}

bool hal_battery_on_demand(const hal_device_t *device) {
    if (!hal_device_ready(device) || device->driver->class_id != HAL_CLASS_BATTERY) return false;
    const hal_battery_api_t *api = device->driver->api;
    return api->on_demand;
}

int hal_battery_percent_from_mv(int mv) {
    int percent = (mv - HAL_BATTERY__EMPTY_MV) * 100 / (HAL_BATTERY__FULL_MV - HAL_BATTERY__EMPTY_MV);
    return percent < 0 ? 0 : percent > 100 ? 100 : percent;
}
