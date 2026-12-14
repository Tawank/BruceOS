#pragma once

#include "hal.h"

/* Operations of a HAL_CLASS_ENCODER driver. */
typedef struct {
    /* Detents turned since the last read, clockwise positive. */
    int (*read)(const hal_device_t *device);
} hal_encoder_api_t;

/* 0 for a device that isn't a ready encoder. */
int hal_encoder_read(const hal_device_t *device);
