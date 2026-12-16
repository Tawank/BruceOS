#pragma once

#include "core_sdk/bluetooth_gatt.h"

typedef struct {
    int control, position;
} idasen_t;

bool idasen__detect(idasen_t *desk, int count);
int idasen__height(const idasen_t *desk, bluetooth_gatt__value_t *value);
bruce_result_t idasen__move(const idasen_t *desk, const bluetooth_gatt__value_t *value, int direction);
