#include "uart.h"

#include <stdio.h>
#include <string.h>

#include "core/process/process.h"
#include "core_sdk/permission.h"
#include "core_sdk/uart.h"
#include "hal/hal.h"
#include "hal/hal_gpio.h"
#include "hal/hal_uart.h"

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

/* Physical ports: the hardware controllers plus the software (RMT) ports. */
#define UART__PORTS (SOC_UART_NUM + HAL_SOFT_UART_MAX)
#define UART__MAX_HANDLES 8
#define UART__DEFAULT_RX_BUFFER 512

#if defined(CONFIG_ESP_CONSOLE_UART_NUM)
#define UART__CONSOLE CONFIG_ESP_CONSOLE_UART_NUM
#else
#define UART__CONSOLE (-1)
#endif

typedef struct {
    bool initialized;
    size_t references;
    int hal_port; /* The port number passed to the hal_uart_* calls. */
    int rx, tx;   /* Pins, for matching an AUTO open to an already-open port. */
    const hal_device_t *device; /* Opened device: a caller's (bound) or own_device. */
    /* Storage for a device the core synthesizes for an app open (must outlive it). */
    hal_device_t own_device;
    hal_uart_config_t own_config;
    hal_pin_map_t own_pins[2];
    char own_name[12];
    SemaphoreHandle_t io; /* Recursive: serializes I/O and holds a transaction. */
    StaticSemaphore_t io_storage;
} uart__port_t;

typedef struct {
    bool in_use;
    bruce_uart_id_t id;
    bruce_process_id_t owner;        /* INVALID for a core-bound handle. */
    bruce_resource_id_t resource_id; /* INVALID for a core-bound handle. */
    int index;                       /* Into s_ports. */
} uart__slot_t;

static uart__port_t s_ports[UART__PORTS];
static uart__slot_t s_slots[UART__MAX_HANDLES];
static bruce_uart_id_t s_next_id = 1;
static StaticSemaphore_t s_mutex_storage;
static SemaphoreHandle_t s_mutex;
static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;

static void uart__lock(void) {
    if (s_mutex == NULL) {
        portENTER_CRITICAL(&s_init_mux);
        if (s_mutex == NULL) s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_storage);
        portEXIT_CRITICAL(&s_init_mux);
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
}

static void uart__unlock(void) { xSemaphoreGive(s_mutex); }

/* Map a port number to its s_ports index; -1 if out of range. */
static int uart__index(int port) {
    if (port >= 0 && port < SOC_UART_NUM) return port;
    if (HAL_UART_IS_SOFT(port) && (port - HAL_SOFT_UART_BASE) < HAL_SOFT_UART_MAX)
        return SOC_UART_NUM + (port - HAL_SOFT_UART_BASE);
    return -1;
}

static int uart__find_locked(bruce_uart_id_t id) {
    if (id == BRUCE_UART_ID_INVALID) return -1;
    for (int i = 0; i < UART__MAX_HANDLES; ++i)
        if (s_slots[i].in_use && s_slots[i].id == id) return i;
    return -1;
}

/* Called with the global lock held. Drops a reference and closes on the last. */
static void uart__release_locked(uart__slot_t *slot) {
    uart__port_t *p = &s_ports[slot->index];
    memset(slot, 0, sizeof(*slot));
    if (p->references > 0 && --p->references == 0) {
        if (p->device != NULL) hal_uart_close(p->device);
        p->initialized = false;
        p->device = NULL;
        p->hal_port = -1;
        p->rx = p->tx = -1;
        /* p->io is kept (static storage) for the port's next use. */
    }
}

static void uart__cleanup(void *context) {
    uart__lock();
    uart__slot_t *slot = context;
    if (slot->in_use) uart__release_locked(slot);
    uart__unlock();
}

static SemaphoreHandle_t uart__port_mutex(uart__port_t *p) {
    if (p->io == NULL) p->io = xSemaphoreCreateRecursiveMutexStatic(&p->io_storage);
    return p->io;
}

/* Reserve a free slot and assign it an id (global lock held). Returns index or -1. */
static int uart__take_slot_locked(int port_index, bruce_uart_id_t *out_id) {
    int si = -1;
    for (int i = 0; i < UART__MAX_HANDLES; ++i)
        if (!s_slots[i].in_use) { si = i; break; }
    if (si < 0) return -1;
    s_slots[si].in_use = true;
    s_slots[si].index = port_index;
    s_slots[si].owner = BRUCE_PROCESS_ID_INVALID;
    s_slots[si].resource_id = BRUCE_RESOURCE_ID_INVALID;
    bruce_uart_id_t id = s_next_id++;
    if (s_next_id == BRUCE_UART_ID_INVALID) s_next_id = 1;
    s_slots[si].id = id;
    *out_id = id;
    return si;
}

/* True when a HAL device is a UART line apps can attach to: a bus-less,
 * driverless (HAL_CLASS_NONE, driven by code) device whose config is a
 * hal_uart_config_t on a real port and that exposes an rx or tx pin. Board
 * UART headers and external-module UARTs match; I2C/SPI children (which have a
 * parent bus) and driver-backed devices do not. */
static bool uart__device_is_uart(const hal_device_t *device) {
    if (device == NULL || device->config == NULL) return false;
    if (device->bus != NULL || device->driver != NULL) return false;
    const hal_uart_config_t *cfg = device->config;
    if (uart__index(cfg->port) < 0) return false;
    return hal_device_pin(device, "rx") != NULL || hal_device_pin(device, "tx") != NULL;
}

/* Global lock held. Opens `device`'s controller if it isn't open yet and
 * reserves a handle slot for it. Returns the slot index, or -1 with *err set. */
static int uart__attach_locked(const hal_device_t *device, int rx_buffer, bruce_result_t *err) {
    const hal_uart_config_t *cfg = device->config;
    int idx = uart__index(cfg->port);
    if (idx < 0) {
        *err = BRUCE_ERR_INVALID_ARGUMENT;
        return -1;
    }
    uart__port_t *p = &s_ports[idx];
    (void)uart__port_mutex(p);
    bool opened_here = false;
    if (!p->initialized) {
        if (!hal_uart_open(device, rx_buffer > 0 ? rx_buffer : UART__DEFAULT_RX_BUFFER)) {
            *err = BRUCE_ERR_BUSY;
            return -1;
        }
        p->initialized = true;
        p->device = device;
        p->hal_port = cfg->port;
        p->rx = hal_pin_soc_gpio(hal_device_pin(device, "rx"));
        p->tx = hal_pin_soc_gpio(hal_device_pin(device, "tx"));
        opened_here = true;
    }
    bruce_uart_id_t id;
    int si = uart__take_slot_locked(idx, &id);
    if (si < 0) {
        if (opened_here && p->references == 0 && p->device != NULL) { /* close the port we just opened. */
            hal_uart_close(p->device);
            p->initialized = false;
            p->device = NULL;
        }
        *err = BRUCE_ERR_RESOURCE_LIMIT;
        return -1;
    }
    p->references++;
    *err = BRUCE_OK;
    return si;
}

bruce_result_t uart__bind_device(const hal_device_t *device, int rx_buffer, bruce_uart_id_t *out) {
    if (out != NULL) *out = BRUCE_UART_ID_INVALID;
    if (device == NULL || device->config == NULL || out == NULL) return BRUCE_ERR_INVALID_ARGUMENT;

    uart__lock();
    bruce_result_t err = BRUCE_OK;
    int si = uart__attach_locked(device, rx_buffer, &err);
    if (si < 0) {
        uart__unlock();
        return err;
    }
    *out = s_slots[si].id;
    uart__unlock();
    return BRUCE_OK;
}

typedef struct {
    bruce_uart_info_t *out;
    size_t capacity;
    size_t count;
} uart__list_ctx_t;

/* Global lock held (called via hal__for_each from uart__list). */
static void uart__list_visit(const hal_device_t *device, void *context) {
    uart__list_ctx_t *ctx = context;
    if (!uart__device_is_uart(device)) return;
    size_t i = ctx->count++;
    if (ctx->out == NULL || i >= ctx->capacity) return;
    const hal_uart_config_t *cfg = device->config;
    bruce_uart_info_t *info = &ctx->out[i];
    memset(info, 0, sizeof(*info));
    snprintf(info->name, sizeof(info->name), "%s", device->name != NULL ? device->name : "");
    info->rx = hal_pin_soc_gpio(hal_device_pin(device, "rx"));
    info->tx = hal_pin_soc_gpio(hal_device_pin(device, "tx"));
    info->baud = cfg->baud;
    info->software = cfg->software || HAL_UART_IS_SOFT(cfg->port);
    int idx = uart__index(cfg->port);
    info->open = idx >= 0 && s_ports[idx].initialized && s_ports[idx].references > 0;
}

bruce_result_t uart__list(bruce_uart_info_t *out, size_t capacity, size_t *out_count) {
    if (out_count != NULL) *out_count = 0;
    uart__list_ctx_t ctx = {.out = out, .capacity = out != NULL ? capacity : 0, .count = 0};
    uart__lock();
    hal__for_each(uart__list_visit, &ctx);
    uart__unlock();
    if (out_count != NULL) *out_count = ctx.count;
    return BRUCE_OK;
}

bruce_result_t uart__open_device(const char *name, int rx_buffer, bruce_uart_id_t *out) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_GPIO);
    if (permission != BRUCE_OK) return permission;
    if (out != NULL) *out = BRUCE_UART_ID_INVALID;
    if (name == NULL || out == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    const hal_device_t *device = hal_device_find(name);
    if (device == NULL || !uart__device_is_uart(device)) return BRUCE_ERR_NOT_FOUND;
    bruce_process_id_t owner = process__current_id();

    uart__lock();
    bruce_result_t err = BRUCE_OK;
    int si = uart__attach_locked(device, rx_buffer, &err);
    if (si < 0) {
        uart__unlock();
        return err;
    }
    bruce_uart_id_t id = s_slots[si].id;
    uart__unlock();

    bruce_resource_id_t resource = process_registry__resource_register(uart__cleanup, &s_slots[si]);
    if (resource == BRUCE_RESOURCE_ID_INVALID) {
        uart__cleanup(&s_slots[si]);
        return BRUCE_ERR_RESOURCE_LIMIT;
    }
    uart__lock();
    s_slots[si].owner = owner;
    s_slots[si].resource_id = resource;
    uart__unlock();
    *out = id;
    return BRUCE_OK;
}

bruce_result_t uart__open(const bruce_uart_config_t *config, bruce_uart_id_t *out) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_GPIO);
    if (permission != BRUCE_OK) return permission;
    if (out != NULL) *out = BRUCE_UART_ID_INVALID;
    if (config == NULL || out == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (config->rx < 0 && config->tx < 0) return BRUCE_ERR_INVALID_ARGUMENT;
    if (config->rx >= 0 && !GPIO_IS_VALID_GPIO(config->rx)) return BRUCE_ERR_INVALID_ARGUMENT;
    if (config->tx >= 0 && !GPIO_IS_VALID_OUTPUT_GPIO(config->tx)) return BRUCE_ERR_INVALID_ARGUMENT;
    uint32_t baud = config->baud != 0 ? config->baud : 9600u;
    bruce_process_id_t owner = process__current_id();

    uart__lock();
    /* Reuse a port already open on these exact pins. */
    int idx = -1;
    for (int i = 0; i < UART__PORTS; ++i)
        if (s_ports[i].initialized && s_ports[i].rx == config->rx && s_ports[i].tx == config->tx) {
            idx = i;
            break;
        }
    if (idx < 0) {
        /* Pick a fresh physical port and open a synthesized device on it. */
        int port = BRUCE_UART_PORT_AUTO;
        if (config->port != BRUCE_UART_PORT_AUTO) {
            if (uart__index(config->port) < 0) {
                uart__unlock();
                return BRUCE_ERR_INVALID_ARGUMENT;
            }
            port = config->port;
        } else if (!config->software && config->rx >= 0) { /* a hardware controller needs an RX pin. */
            for (int pt = 0; pt < SOC_UART_NUM; ++pt)
                if (pt != UART__CONSOLE && !s_ports[pt].initialized) { port = pt; break; }
        }
        if (port == BRUCE_UART_PORT_AUTO) /* software requested, transmit-only, or no free controller. */
            for (int k = 0; k < HAL_SOFT_UART_MAX; ++k)
                if (!s_ports[SOC_UART_NUM + k].initialized) { port = HAL_SOFT_UART_BASE + k; break; }
        if (port == BRUCE_UART_PORT_AUTO) {
            uart__unlock();
            return BRUCE_ERR_BUSY;
        }
        idx = uart__index(port);
        uart__port_t *p = &s_ports[idx];
        if (p->initialized) { /* explicit port already open on other pins. */
            uart__unlock();
            return BRUCE_ERR_BUSY;
        }
        (void)uart__port_mutex(p);
        snprintf(p->own_name, sizeof(p->own_name), "uart@%d", port);
        p->own_config = (hal_uart_config_t){
            .port = (uint8_t)port,
            .baud = baud,
            .reset_pins_on_close = true,
            .software = HAL_UART_IS_SOFT(port) || config->software,
        };
        uint8_t pins = 0;
        if (config->rx >= 0)
            p->own_pins[pins++] = (hal_pin_map_t){.role = "rx", .pin = HAL_SOC_PIN(config->rx)};
        if (config->tx >= 0)
            p->own_pins[pins++] = (hal_pin_map_t){.role = "tx", .pin = HAL_SOC_PIN(config->tx)};
        p->own_device = (hal_device_t){
            .name = p->own_name, .pins = p->own_pins, .pin_count = pins, .config = &p->own_config,
        };
        int rx_buffer = config->rx_buffer > 0 ? config->rx_buffer : UART__DEFAULT_RX_BUFFER;
        if (!hal_uart_open(&p->own_device, rx_buffer)) {
            uart__unlock();
            return BRUCE_ERR_BUSY;
        }
        p->initialized = true;
        p->device = &p->own_device;
        p->hal_port = port;
        p->rx = config->rx;
        p->tx = config->tx;
    }
    uart__port_t *p = &s_ports[idx];
    bruce_uart_id_t id;
    int si = uart__take_slot_locked(idx, &id);
    if (si < 0) {
        if (p->references == 0 && p->device != NULL) {
            hal_uart_close(p->device);
            p->initialized = false;
            p->device = NULL;
        }
        uart__unlock();
        return BRUCE_ERR_RESOURCE_LIMIT;
    }
    p->references++;
    uart__unlock();

    bruce_resource_id_t resource = process_registry__resource_register(uart__cleanup, &s_slots[si]);
    if (resource == BRUCE_RESOURCE_ID_INVALID) {
        uart__cleanup(&s_slots[si]);
        return BRUCE_ERR_RESOURCE_LIMIT;
    }
    uart__lock();
    s_slots[si].owner = owner;
    s_slots[si].resource_id = resource;
    uart__unlock();
    *out = id;
    return BRUCE_OK;
}

/* Resolve a handle to its port number and I/O mutex. */
static bruce_result_t uart__resolve(bruce_uart_id_t id, int *out_port, SemaphoreHandle_t *out_io) {
    uart__lock();
    int si = uart__find_locked(id);
    if (si < 0) {
        uart__unlock();
        return BRUCE_ERR_NOT_FOUND;
    }
    uart__port_t *p = &s_ports[s_slots[si].index];
    *out_port = p->hal_port;
    *out_io = p->io;
    uart__unlock();
    return BRUCE_OK;
}

bruce_result_t uart__write(bruce_uart_id_t uart, const void *data, size_t size, size_t *out_written) {
    int port;
    SemaphoreHandle_t io;
    bruce_result_t result = uart__resolve(uart, &port, &io);
    if (result != BRUCE_OK) return result;
    xSemaphoreTakeRecursive(io, portMAX_DELAY);
    int written = hal_uart_write(port, data, size);
    xSemaphoreGiveRecursive(io);
    if (written < 0) return BRUCE_ERR_IO;
    if (out_written != NULL) *out_written = (size_t)written;
    return BRUCE_OK;
}

bruce_result_t
uart__read(bruce_uart_id_t uart, void *data, size_t size, uint32_t timeout_ms, size_t *out_read) {
    int port;
    SemaphoreHandle_t io;
    bruce_result_t result = uart__resolve(uart, &port, &io);
    if (result != BRUCE_OK) return result;
    xSemaphoreTakeRecursive(io, portMAX_DELAY);
    int count = hal_uart_read(port, data, size, pdMS_TO_TICKS(timeout_ms));
    xSemaphoreGiveRecursive(io);
    if (count < 0) return BRUCE_ERR_IO;
    if (out_read != NULL) *out_read = (size_t)count;
    return BRUCE_OK;
}

bruce_result_t uart__flush(bruce_uart_id_t uart) {
    int port;
    SemaphoreHandle_t io;
    bruce_result_t result = uart__resolve(uart, &port, &io);
    if (result != BRUCE_OK) return result;
    xSemaphoreTakeRecursive(io, portMAX_DELAY);
    hal_uart_flush_input(port);
    xSemaphoreGiveRecursive(io);
    return BRUCE_OK;
}

bruce_result_t uart__drain(bruce_uart_id_t uart, uint32_t timeout_ms) {
    int port;
    SemaphoreHandle_t io;
    bruce_result_t result = uart__resolve(uart, &port, &io);
    if (result != BRUCE_OK) return result;
    xSemaphoreTakeRecursive(io, portMAX_DELAY);
    bool ok = hal_uart_wait_tx_done(port, pdMS_TO_TICKS(timeout_ms));
    xSemaphoreGiveRecursive(io);
    return ok ? BRUCE_OK : BRUCE_ERR_TIMEOUT;
}

bruce_result_t uart__set_baud(bruce_uart_id_t uart, uint32_t baud) {
    int port;
    SemaphoreHandle_t io;
    bruce_result_t result = uart__resolve(uart, &port, &io);
    if (result != BRUCE_OK) return result;
    xSemaphoreTakeRecursive(io, portMAX_DELAY);
    bool ok = hal_uart_set_baudrate(port, baud);
    xSemaphoreGiveRecursive(io);
    return ok ? BRUCE_OK : BRUCE_ERR_IO;
}

bruce_result_t uart__acquire(bruce_uart_id_t uart, uint32_t timeout_ms) {
    int port;
    SemaphoreHandle_t io;
    bruce_result_t result = uart__resolve(uart, &port, &io);
    if (result != BRUCE_OK) return result;
    return xSemaphoreTakeRecursive(io, pdMS_TO_TICKS(timeout_ms)) == pdTRUE ? BRUCE_OK : BRUCE_ERR_BUSY;
}

bruce_result_t uart__release(bruce_uart_id_t uart) {
    int port;
    SemaphoreHandle_t io;
    bruce_result_t result = uart__resolve(uart, &port, &io);
    if (result != BRUCE_OK) return result;
    return xSemaphoreGiveRecursive(io) == pdTRUE ? BRUCE_OK : BRUCE_ERR_INVALID_STATE;
}

bruce_result_t uart__unbind(bruce_uart_id_t uart) {
    uart__lock();
    int si = uart__find_locked(uart);
    if (si < 0) {
        uart__unlock();
        return BRUCE_ERR_NOT_FOUND;
    }
    uart__release_locked(&s_slots[si]);
    uart__unlock();
    return BRUCE_OK;
}

bruce_result_t uart__close(bruce_uart_id_t uart) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_GPIO);
    if (permission != BRUCE_OK) return permission;
    bruce_process_id_t owner = process__current_id();
    uart__lock();
    int si = uart__find_locked(uart);
    if (si < 0 || s_slots[si].owner != owner) {
        uart__unlock();
        return si < 0 ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_PERMISSION;
    }
    bruce_resource_id_t resource = s_slots[si].resource_id;
    uart__release_locked(&s_slots[si]);
    uart__unlock();
    return process_registry__resource_release(resource);
}
