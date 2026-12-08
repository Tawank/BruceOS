#include <string.h>

#include "core/process/process.h"
#include "core_sdk/permission.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/task.h"
#include "hal/hal_rf.h"
#include "rf_decode.h"
#include "rf_detect.h"
#include "rf_internal.h"

#define RF_LISTEN_LISTENERS_MAX 2
#define RF_LISTEN_QUEUE 4
#define RF_LISTEN_CHUNK 256      /* Readings per capture: 12.8 ms, then the bus is free a moment. */
#define RF_LISTEN_WINDOW_MS 100  /* Capturing this long, then a tick for the tasks below. */
#define RF_LISTEN_BURST_WINDOWS 3 /* Or this many windows while a burst goes on. */
#define RF_LISTEN_SWEEP_MS 250
#define RF_LISTEN_RETRY_MS 100
#define RF_LISTEN_PRIORITY 7 /* As rf__capture(): above the modem, GPS and e-paper. */
#define RF_LISTEN_STACK 6144 /* rtl_433's slicers keep bit buffers on it. */
#define RF_LISTEN_NO_SIGNAL_DBM -128
/* Radios with a data output (hal_rf_receive) hand over whole frames. */
#define RF_LISTEN_FRAME_WAIT_MS 100       /* Then the task checks its config and sweeps. */
#define RF_LISTEN_FRAME_MIN_PULSES 16     /* Bruce's: a frame with fewer edges is noise. */
#define RF_LISTEN_FRAME_QUIET_MS 1000     /* No sweep this soon after a frame: a press may go on. */

typedef struct {
    rf__module_t *module;
    bruce_process_id_t process; /* BRUCE_PROCESS_ID_INVALID when the slot is free. */
    bruce_resource_id_t resource;
    bruce_rf_listen_t config;
    int8_t sweep_dbm[BRUCE_RF_SWEEP_MAX];
    uint32_t sweeps;
    bruce_rf_burst_t *queue;
    uint8_t head;
    uint8_t used;
} rf_listener_t;

struct rf_listen {
    rf_listener_t listeners[RF_LISTEN_LISTENERS_MAX];
    uint32_t frequency_khz;
    bool stop;
    /* The task's own. */
    rf_detect_t detect;
    int8_t readings[RF_LISTEN_CHUNK];
    int32_t pulses[BRUCE_RF_BURST_PULSES_MAX];
    int8_t peak_dbm; /* Since the last sweep. */
    uint64_t burst_ms;
    bruce_rf_burst_t burst;
    pulse_data_t pulse_data;
};

static void *rf_listen__alloc(size_t size) {
    return heap_caps_calloc_prefer(1, size, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
}

bool rf_listen__includes(const rf_listen_t *listen, bruce_process_id_t process) {
    if (listen == NULL || process == BRUCE_PROCESS_ID_INVALID) return false;
    for (size_t i = 0; i < RF_LISTEN_LISTENERS_MAX; ++i) {
        if (listen->listeners[i].process == process) return true;
    }
    return false;
}

bool rf_listen__others(const rf_listen_t *listen, bruce_process_id_t process) {
    if (listen == NULL) return false;
    for (size_t i = 0; i < RF_LISTEN_LISTENERS_MAX; ++i) {
        bruce_process_id_t other = listen->listeners[i].process;
        if (other != BRUCE_PROCESS_ID_INVALID && other != process) return true;
    }
    return false;
}

static rf_listener_t *rf_listen__find(rf_listen_t *listen, bruce_process_id_t process) {
    for (size_t i = 0; listen != NULL && i < RF_LISTEN_LISTENERS_MAX; ++i) {
        if (listen->listeners[i].process == process) return &listen->listeners[i];
    }
    return NULL;
}

/* The caller's listener on module `index`; NULL unless it listens. Lock held. */
static rf_listener_t *rf_listen__mine(size_t index) {
    rf__module_t *module = rf__module(index);
    return module == NULL ? NULL : rf_listen__find(module->listen, process__current_id());
}

static void rf_listen__remove_locked(rf_listener_t *listener) {
    heap_caps_free(listener->queue);
    rf_listen_t *listen = listener->module->listen;
    *listener = (rf_listener_t){.process = BRUCE_PROCESS_ID_INVALID, .resource = BRUCE_RESOURCE_ID_INVALID};
    /* The task lets the module go once it sees nobody listens. */
    listen->stop = !rf_listen__others(listen, BRUCE_PROCESS_ID_INVALID);
}

/* The listener's process exited without rf__listen_stop(). */
static void rf_listen__cleanup(void *context) {
    rf__lock();
    rf_listener_t *listener = context;
    if (listener->process != BRUCE_PROCESS_ID_INVALID) rf_listen__remove_locked(listener);
    rf__unlock();
}

static void rf_listen__push_locked(rf_listen_t *listen, const bruce_rf_burst_t *burst) {
    for (size_t i = 0; i < RF_LISTEN_LISTENERS_MAX; ++i) {
        rf_listener_t *listener = &listen->listeners[i];
        if (listener->process == BRUCE_PROCESS_ID_INVALID) continue;
        if (listener->used == RF_LISTEN_QUEUE) {
            listener->head = (uint8_t)((listener->head + 1) % RF_LISTEN_QUEUE);
            listener->used--;
        }
        listener->queue[(listener->head + listener->used) % RF_LISTEN_QUEUE] = *burst;
        listener->used++;
    }
}

static void rf_listen__deliver(rf_listen_t *listen, uint32_t frequency_khz) {
    bruce_rf_burst_t *burst = &listen->burst;
    *burst = (bruce_rf_burst_t){
        .frequency_khz = frequency_khz,
        .time_ms = listen->burst_ms,
        .rssi_dbm = listen->detect.peak_dbm,
        .noise_dbm = (int8_t)rf_detect__floor(&listen->detect),
        .count = (uint16_t)listen->detect.count,
    };
    memcpy(burst->pulses, listen->pulses, listen->detect.count * sizeof(burst->pulses[0]));
    rf_decode__burst(burst, &listen->pulse_data);
    rf__lock();
    rf_listen__push_locked(listen, burst);
    rf__unlock();
}

static bool rf_listen__wants_sweep(const rf_listen_t *listen) {
    for (size_t i = 0; i < RF_LISTEN_LISTENERS_MAX; ++i) {
        const rf_listener_t *listener = &listen->listeners[i];
        if (listener->process != BRUCE_PROCESS_ID_INVALID && listener->config.sweep_count > 0) return true;
    }
    return false;
}

static void rf_listen__sweep(rf__module_t *module, rf_listen_t *listen) {
    for (size_t i = 0; i < RF_LISTEN_LISTENERS_MAX; ++i) {
        rf_listener_t *listener = &listen->listeners[i];
        rf__lock();
        bruce_process_id_t process = listener->process;
        bruce_rf_listen_t config = listener->config;
        rf__unlock();
        if (process == BRUCE_PROCESS_ID_INVALID) continue;
        int8_t dbm[BRUCE_RF_SWEEP_MAX];
        for (size_t f = 0; f < config.sweep_count; ++f) {
            int16_t reading = RF_LISTEN_NO_SIGNAL_DBM;
            rf__radio_take(module);
            if (hal_rf_rssi(module->device, config.sweep_khz[f], &reading) != BRUCE_OK) reading = RF_LISTEN_NO_SIGNAL_DBM;
            rf__radio_give(module);
            if (config.sweep_khz[f] == config.frequency_khz && listen->peak_dbm > reading) reading = listen->peak_dbm;
            dbm[f] = (int8_t)(reading < RF_LISTEN_NO_SIGNAL_DBM ? RF_LISTEN_NO_SIGNAL_DBM : reading);
        }
        rf__lock();
        if (listener->process == process) {
            memcpy(listener->sweep_dbm, dbm, config.sweep_count);
            listener->sweeps++;
        }
        rf__unlock();
    }
    listen->peak_dbm = RF_LISTEN_NO_SIGNAL_DBM;
}

/* Feeds one capture; `start_us` is when its first reading was taken. */
static void rf_listen__feed(rf_listen_t *listen, uint32_t frequency_khz, int64_t start_us) {
    for (size_t i = 0; i < RF_LISTEN_CHUNK; ++i) {
        int8_t dbm = listen->readings[i];
        if (dbm > listen->peak_dbm) listen->peak_dbm = dbm;
        bool active = listen->detect.active;
        if (rf_detect__feed(&listen->detect, dbm)) rf_listen__deliver(listen, frequency_khz);
        if (!active && listen->detect.active) {
            listen->burst_ms = (uint64_t)(start_us + (int64_t)i * BRUCE_RF_SAMPLE_US) / 1000u;
        }
    }
}

/* One frame from a radio with a data output; false when it has none. */
static bool rf_listen__frame(rf__module_t *module, rf_listen_t *listen, uint32_t frequency_khz, int64_t *frame_us) {
    size_t count = 0;
    int8_t peak_dbm = RF_LISTEN_NO_SIGNAL_DBM;
    rf__radio_take(module);
    bruce_result_t result = hal_rf_receive(module->device, frequency_khz, RF_LISTEN_FRAME_WAIT_MS, listen->pulses,
                                           BRUCE_RF_BURST_PULSES_MAX - 1, &count, &peak_dbm);
    rf__radio_give(module);
    if (result == BRUCE_ERR_UNSUPPORTED) return false;
    if (result != BRUCE_OK && result != BRUCE_ERR_TIMEOUT) vTaskDelay(pdMS_TO_TICKS(RF_LISTEN_RETRY_MS));
    if (result != BRUCE_OK || count < RF_LISTEN_FRAME_MIN_PULSES) return true;

    int64_t now = esp_timer_get_time();
    int64_t length_us = HAL_RF_FRAME_GAP_US;
    for (size_t i = 0; i < count; ++i) length_us += listen->pulses[i] < 0 ? -listen->pulses[i] : listen->pulses[i];
    /* The quiet that ended it, as a burst from the readings path ends. */
    listen->pulses[count++] = -HAL_RF_FRAME_GAP_US;
    listen->burst_ms = (uint64_t)(now - length_us) / 1000u;
    listen->detect.count = count;
    listen->detect.peak_dbm = peak_dbm;
    if (peak_dbm > listen->peak_dbm) listen->peak_dbm = peak_dbm;
    *frame_us = now;
    rf_listen__deliver(listen, frequency_khz);
    return true;
}

static void rf_listen__task(void *context) {
    rf__module_t *module = context;
    rf_listen_t *listen = module->listen;
    uint32_t listening_khz = 0;
    int64_t window_us = esp_timer_get_time(), sweep_us = window_us, last_us = 0, frame_us = 0;
    bool frames = true; /* Until the radio says it has no data output. */
    for (;;) {
        rf__lock();
        if (listen->stop) {
            module->listen = NULL;
            rf__radio_take(module);
            hal_device_put(module->device);
            rf__radio_give(module);
            rf__unlock();
            heap_caps_free(listen);
            vTaskDelete(NULL);
        }
        uint32_t frequency_khz = listen->frequency_khz;
        bool sweep = rf_listen__wants_sweep(listen);
        rf__unlock();

        int64_t now = esp_timer_get_time();
        if (frequency_khz != listening_khz) {
            rf_detect__init(&listen->detect, listen->pulses, BRUCE_RF_BURST_PULSES_MAX, BRUCE_RF_SAMPLE_US);
            listening_khz = frequency_khz;
            last_us = 0;
        }
        bool quiet = frames ? now - frame_us >= RF_LISTEN_FRAME_QUIET_MS * 1000 : !listen->detect.active;
        if (sweep && quiet && now - sweep_us >= RF_LISTEN_SWEEP_MS * 1000) {
            rf_listen__sweep(module, listen);
            sweep_us = esp_timer_get_time();
            last_us = 0;
            continue;
        }
        if (frames) {
            frames = rf_listen__frame(module, listen, frequency_khz, &frame_us);
            if (frames) continue;
        }
        if (last_us != 0 && rf_detect__hold(&listen->detect, (uint32_t)(now - last_us))) {
            rf_listen__deliver(listen, frequency_khz);
        }
        rf__radio_take(module);
        bruce_result_t captured =
            hal_rf_capture(module->device, frequency_khz, BRUCE_RF_SAMPLE_US, listen->readings, RF_LISTEN_CHUNK);
        rf__radio_give(module);
        if (captured != BRUCE_OK) {
            vTaskDelay(pdMS_TO_TICKS(RF_LISTEN_RETRY_MS));
            last_us = 0;
            continue;
        }
        last_us = esp_timer_get_time();
        rf_listen__feed(listen, frequency_khz, last_us - RF_LISTEN_CHUNK * BRUCE_RF_SAMPLE_US);

        int64_t busy_us = last_us - window_us;
        if (busy_us >= RF_LISTEN_WINDOW_MS * 1000 &&
            (!listen->detect.active || busy_us >= RF_LISTEN_BURST_WINDOWS * RF_LISTEN_WINDOW_MS * 1000)) {
            vTaskDelay(1);
            window_us = esp_timer_get_time();
        }
    }
}

/* A new listener in `listen`, with its queue; NULL when there's no room. */
static rf_listener_t *rf_listen__add_locked(rf__module_t *module, rf_listen_t *listen, bruce_process_id_t process) {
    rf_listener_t *listener = rf_listen__find(listen, BRUCE_PROCESS_ID_INVALID);
    if (listener == NULL) return NULL;
    listener->queue = rf_listen__alloc(RF_LISTEN_QUEUE * sizeof(bruce_rf_burst_t));
    if (listener->queue == NULL) return NULL;
    listener->module = module;
    listener->process = process;
    listener->resource = BRUCE_RESOURCE_ID_INVALID;
    return listener;
}

static bruce_result_t rf_listen__start_locked(rf__module_t *module) {
    rf_listen_t *listen = rf_listen__alloc(sizeof(*listen));
    if (listen == NULL) return BRUCE_ERR_NO_MEMORY;
    for (size_t i = 0; i < RF_LISTEN_LISTENERS_MAX; ++i) listen->listeners[i].process = BRUCE_PROCESS_ID_INVALID;
    listen->peak_dbm = RF_LISTEN_NO_SIGNAL_DBM;
    bruce_result_t result = hal_device_get(module->device);
    if (result != BRUCE_OK) {
        heap_caps_free(listen);
        return result;
    }
    module->listen = listen;
    return BRUCE_OK;
}

static bool rf_listen__config_ok(const rf__module_t *module, const bruce_rf_listen_t *config) {
    return config != NULL && config->sweep_count <= BRUCE_RF_SWEEP_MAX &&
           hal_rf_tunes(module->device, config->frequency_khz);
}

bruce_result_t rf__listen(size_t index, const bruce_rf_listen_t *config) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_RF);
    if (result != BRUCE_OK) return result;
    bruce_process_id_t caller = process__current_id();
    rf__lock();
    rf__module_t *module = rf__module(index);
    if (module == NULL) result = BRUCE_ERR_NOT_FOUND;
    else if (!rf_listen__config_ok(module, config)) result = BRUCE_ERR_INVALID_ARGUMENT;
    else if (module->owner != BRUCE_PROCESS_ID_INVALID) result = BRUCE_ERR_BUSY;
    else if (rf_listen__others(module->listen, caller) && module->listen->frequency_khz != config->frequency_khz) {
        result = BRUCE_ERR_BUSY;
    }
    bool starting = result == BRUCE_OK && module->listen == NULL;
    if (starting) result = rf_listen__start_locked(module);
    if (result != BRUCE_OK) {
        rf__unlock();
        return result;
    }
    rf_listen_t *listen = module->listen;
    rf_listener_t *listener = rf_listen__find(listen, caller);
    bool added = listener == NULL;
    if (added) listener = rf_listen__add_locked(module, listen, caller);
    if (listener == NULL) {
        listen->stop = !rf_listen__others(listen, BRUCE_PROCESS_ID_INVALID);
        result = BRUCE_ERR_NO_MEMORY;
    } else {
        if (memcmp(listener->config.sweep_khz, config->sweep_khz, sizeof(config->sweep_khz)) != 0) {
            memset(listener->sweep_dbm, RF_LISTEN_NO_SIGNAL_DBM, sizeof(listener->sweep_dbm));
        }
        listener->config = *config;
        listen->frequency_khz = config->frequency_khz;
        listen->stop = false;
    }
    if (starting && (listener == NULL || xTaskCreate(rf_listen__task, "rf_listen", RF_LISTEN_STACK, module,
                                                     RF_LISTEN_PRIORITY, NULL) != pdPASS)) {
        if (listener != NULL) heap_caps_free(listener->queue);
        module->listen = NULL;
        hal_device_put(module->device);
        heap_caps_free(listen);
        rf__unlock();
        return BRUCE_ERR_NO_MEMORY;
    }
    rf__unlock();
    if (result != BRUCE_OK || !added) return result;

    /* Outside the lock: process teardown runs rf_listen__cleanup() under the registry's. */
    bruce_resource_id_t resource = process_registry__resource_register(rf_listen__cleanup, listener);
    rf__lock();
    if (resource == BRUCE_RESOURCE_ID_INVALID) {
        rf_listen__remove_locked(listener);
        result = BRUCE_ERR_RESOURCE_LIMIT;
    } else {
        listener->resource = resource;
    }
    rf__unlock();
    return result;
}

bruce_result_t rf__listen_stop(size_t index) {
    rf__lock();
    rf_listener_t *listener = rf_listen__mine(index);
    if (listener == NULL) {
        rf__unlock();
        return BRUCE_ERR_NOT_FOUND;
    }
    bruce_resource_id_t resource = listener->resource;
    rf_listen__remove_locked(listener);
    rf__unlock();
    if (resource != BRUCE_RESOURCE_ID_INVALID) (void)process_registry__resource_release(resource);
    return BRUCE_OK;
}

bruce_result_t rf__burst_read(size_t index, bruce_rf_burst_t *out_burst) {
    if (out_burst == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    rf__lock();
    rf_listener_t *listener = rf_listen__mine(index);
    bruce_result_t result = listener == NULL ? BRUCE_ERR_NOT_FOUND : listener->used == 0 ? BRUCE_ERR_TIMEOUT : BRUCE_OK;
    if (result == BRUCE_OK) {
        *out_burst = listener->queue[listener->head];
        listener->head = (uint8_t)((listener->head + 1) % RF_LISTEN_QUEUE);
        listener->used--;
    }
    rf__unlock();
    return result;
}

bruce_result_t rf__sweep_read(size_t index, int8_t *out_dbm, size_t count, uint32_t *out_sweeps) {
    if (out_dbm == NULL && count > 0) return BRUCE_ERR_INVALID_ARGUMENT;
    rf__lock();
    rf_listener_t *listener = rf_listen__mine(index);
    if (listener == NULL) {
        rf__unlock();
        return BRUCE_ERR_NOT_FOUND;
    }
    size_t n = count < listener->config.sweep_count ? count : listener->config.sweep_count;
    if (n > 0) memcpy(out_dbm, listener->sweep_dbm, n);
    if (out_sweeps != NULL) *out_sweeps = listener->sweeps;
    rf__unlock();
    return BRUCE_OK;
}
