#pragma once

#include "hal.h"

typedef struct {
    int percent;   /* 0-100. */
    bool charging; /* On external power: charging or full. */
} hal_battery_reading_t;

/* Operations of a HAL_CLASS_BATTERY driver. */
typedef struct {
    bruce_result_t (*read)(const hal_device_t *device, hal_battery_reading_t *out);
    /* Costs no bus traffic: Core reads it when asked instead of polling it from device_bus. */
    bool on_demand;
} hal_battery_api_t;

/* Reads a ready battery device. */
bruce_result_t hal_battery_read(const hal_device_t *device, hal_battery_reading_t *out);
bool hal_battery_on_demand(const hal_device_t *device);

/* For drivers that only know the cell's voltage: a linear estimate, 3.3 V empty to 4.15 V full. */
int hal_battery_percent_from_mv(int mv);
