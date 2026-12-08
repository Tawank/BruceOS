#pragma once

#include "core_sdk/process.h"
#include "core_sdk/rf.h"
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/semphr.h"
#include "hal/hal.h"

typedef struct rf_listen rf_listen_t;

typedef struct {
    const hal_device_t *device;
    bruce_process_id_t owner; /* Holds it with rf__open(). */
    bruce_resource_id_t resource;
    rf_listen_t *listen; /* While anyone listens. */
    /* Held while using the chip (a capture, a sweep, a transmit, letting it
     * go), so a transmit and the listen task take turns. Taken after the
     * module lock when both are held. */
    SemaphoreHandle_t radio;
    StaticSemaphore_t radio_storage;
} rf__module_t;

/* The board's modules behind one lock, which the RF calls hold briefly. */
void rf__lock(void);
void rf__unlock(void);
/* NULL when `index` is out of range; call with the lock held. */
rf__module_t *rf__module(size_t index);

void rf__radio_take(rf__module_t *module);
void rf__radio_give(rf__module_t *module);

/* Whether `process` listens; false for NULL. */
bool rf_listen__includes(const rf_listen_t *listen, bruce_process_id_t process);
/* Whether a process other than `process` listens; false for NULL. */
bool rf_listen__others(const rf_listen_t *listen, bruce_process_id_t process);
