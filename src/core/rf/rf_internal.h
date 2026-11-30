#pragma once

#include "core_sdk/process.h"
#include "core_sdk/rf.h"
#include "hal/hal.h"

typedef struct rf_listen rf_listen_t;

typedef struct {
    const hal_device_t *device;
    bruce_process_id_t owner; /* Holds it with rf__open(). */
    bruce_resource_id_t resource;
    rf_listen_t *listen; /* While anyone listens. */
} rf__module_t;

/* The board's modules behind one lock, which the RF calls hold briefly. */
void rf__lock(void);
void rf__unlock(void);
/* NULL when `index` is out of range; call with the lock held. */
rf__module_t *rf__module(size_t index);

/* Whether a process other than `process` listens; false for NULL. */
bool rf_listen__others(const rf_listen_t *listen, bruce_process_id_t process);
