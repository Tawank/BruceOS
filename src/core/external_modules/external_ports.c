#include "external_modules.h"

#include <string.h>

#include "core_sdk/permission.h"
#include "hal/hal_gpio.h"
#include "hal/hal_spi.h"
#include "hal/hal_uart.h"

#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"

typedef struct {
    const char *name;
    hal_uart_config_t uart;
    spi_device_interface_config_t spi;
    hal_pin_map_t pins[2];
    hal_device_state_t state;
    hal_device_t device;
} external_port_t;

static external_port_t s_ports[] = {
    [BRUCE_EXTERNAL_UART] = {.name = "uart"},
    [BRUCE_EXTERNAL_SPI] = {.name = "spi"},
    [BRUCE_EXTERNAL_CH9329] = {.name = "ch9329"},
};

/* Extra active UART instances beyond the first ("uart"): each needs its own
 * device + a distinct controller. Named uart2, uart3... Capped here; the real
 * limit is the free UART controllers (see external_modules__uart_claim). */
#define EXTERNAL_UART_EXTRA 2
static external_port_t s_uart_extra[EXTERNAL_UART_EXTRA];
static char s_uart_extra_names[EXTERNAL_UART_EXTRA][8];

static external_port_t *external_ports__get(bruce_external_port_t type) {
    return (unsigned)type < sizeof(s_ports) / sizeof(s_ports[0]) ? &s_ports[type] : NULL;
}

static const hal_wiring_preset_t *external_ports__preset(bruce_external_port_t type) {
    const char *specific = s_ports[type].name;
    const hal_wiring_preset_t *preset = hal__wiring_preset(specific, 0);
    if (preset == NULL) {
        preset = hal__wiring_preset(type == BRUCE_EXTERNAL_SPI ? "spi-radio" : "gps", 0);
    }
    return preset;
}

static const hal_uart_config_t *external_ports__uart(const hal_wiring_preset_t *preset) {
    const hal_uart_config_t *uart = preset->config;
    if (uart == NULL || uart->port >= UART_NUM_MAX) return NULL;
#if defined(CONFIG_ESP_CONSOLE_UART_NUM) && CONFIG_ESP_CONSOLE_UART_NUM >= 0
    if (uart->port == CONFIG_ESP_CONSOLE_UART_NUM) return NULL;
#endif
    return uart;
}

const char *external_modules__port_preset(bruce_external_port_t type, bruce_external_port_wiring_t *out) {
    if (external_ports__get(type) == NULL) return NULL;
    const hal_wiring_preset_t *preset = external_ports__preset(type);
    if (preset == NULL) return NULL;
    bruce_external_port_wiring_t wiring = {0};
    if (type == BRUCE_EXTERNAL_SPI) {
        if (!hal_device_ready(preset->bus) || preset->bus->driver != &hal_spi_master_driver) return NULL;
        const hal_spi_master_config_t *bus = preset->bus->config;
        wiring.sck = bus->sck;
        wiring.mosi = bus->mosi;
        wiring.miso = bus->miso;
        wiring.cs = hal_pin_soc_gpio(hal__wiring_pin(preset, "cs"));
        if (!GPIO_IS_VALID_OUTPUT_GPIO(wiring.cs)) return NULL;
        int alternate = hal_pin_soc_gpio(hal__wiring_pin(preset, "control"));
        wiring.alternate_cs = GPIO_IS_VALID_OUTPUT_GPIO(alternate) ? alternate : -1;
        wiring.clock_khz = 1000;
    } else {
        const hal_uart_config_t *uart = external_ports__uart(preset);
        if (uart == NULL) return NULL;
        wiring.rx = hal_pin_soc_gpio(hal__wiring_pin(preset, "rx"));
        wiring.tx = hal_pin_soc_gpio(hal__wiring_pin(preset, "tx"));
        if (!GPIO_IS_VALID_GPIO(wiring.rx) || !GPIO_IS_VALID_OUTPUT_GPIO(wiring.tx)) return NULL;
        wiring.baud = type == BRUCE_EXTERNAL_CH9329 ? 9600 : (int)uart->baud;
    }
    if (out != NULL) *out = wiring;
    return preset->label;
}

static bool external_ports__valid(bruce_external_port_t type, const bruce_external_port_wiring_t *wiring) {
    if (type == BRUCE_EXTERNAL_SPI) {
        /* The bus pins come from the picked SPI bus; cs must be a free, distinct output. */
        return GPIO_IS_VALID_OUTPUT_GPIO(wiring->sck) && GPIO_IS_VALID_OUTPUT_GPIO(wiring->mosi) &&
               GPIO_IS_VALID_GPIO(wiring->miso) && GPIO_IS_VALID_OUTPUT_GPIO(wiring->cs) &&
               wiring->cs != wiring->sck && wiring->cs != wiring->mosi && wiring->cs != wiring->miso &&
               wiring->clock_khz >= 100 && wiring->clock_khz <= 40000 && wiring->mode >= 0 &&
               wiring->mode <= 3;
    }
    bruce_external_port_wiring_t preset;
    if (external_modules__port_preset(type, &preset) == NULL) return false;
    return GPIO_IS_VALID_GPIO(wiring->rx) && GPIO_IS_VALID_OUTPUT_GPIO(wiring->tx) &&
           wiring->rx != wiring->tx && wiring->baud >= 1200 && wiring->baud <= 460800;
}

bool external_modules__port_saved(const char *id, bruce_external_port_t type,
                                  bruce_external_port_wiring_t *out) {
    external_port_t *port = external_ports__get(type);
    if (id == NULL || port == NULL || out == NULL) return false;
    bruce_external_port_wiring_t wiring = {0};
    bruce_external_port_wiring_t preset;
    bool have_preset = external_modules__port_preset(type, &preset) != NULL;
    if (type != BRUCE_EXTERNAL_SPI && !have_preset) return false; /* UART needs a board port */
    cJSON *profile = external_modules__config_get(id);
    const char *kind = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(profile, "type"));
    bool valid = kind != NULL && strcmp(kind, port->name) == 0;
    if (valid && type == BRUCE_EXTERNAL_SPI) {
        valid = external_modules__config_int(profile, "cs", &wiring.cs) &&
                external_modules__config_int(profile, "clock_khz", &wiring.clock_khz) &&
                external_modules__config_int(profile, "mode", &wiring.mode);
        /* Bus pins identify the picked bus; a legacy profile without them uses the board bus. */
        if (!(external_modules__config_int(profile, "sck", &wiring.sck) &&
              external_modules__config_int(profile, "mosi", &wiring.mosi) &&
              external_modules__config_int(profile, "miso", &wiring.miso))) {
            if (have_preset) {
                wiring.sck = preset.sck;
                wiring.mosi = preset.mosi;
                wiring.miso = preset.miso;
            } else {
                valid = false;
            }
        }
    } else if (valid) {
        wiring = preset;
        valid = external_modules__config_int(profile, "rx", &wiring.rx) &&
                external_modules__config_int(profile, "tx", &wiring.tx) &&
                external_modules__config_int(profile, "baud", &wiring.baud);
    }
    cJSON_Delete(profile);
    if (!valid || !external_ports__valid(type, &wiring)) return false;
    if (type == BRUCE_EXTERNAL_SPI ? external_modules__gpio_blocked(wiring.cs) :
        external_modules__gpio_blocked(wiring.rx) || external_modules__gpio_blocked(wiring.tx)) return false;
    *out = wiring;
    return true;
}

bruce_result_t external_modules__port_save(const char *id, bruce_external_port_t type,
                                           const bruce_external_port_wiring_t *wiring) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_CONFIG);
    if (result != BRUCE_OK) return result;
    external_port_t *port = external_ports__get(type);
    if (id == NULL || port == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (wiring == NULL) return external_modules__config_set(id, NULL);
    if (!external_ports__valid(type, wiring)) return BRUCE_ERR_INVALID_ARGUMENT;
    if (type == BRUCE_EXTERNAL_SPI) {
        if (external_modules__gpio_blocked(wiring->cs)) return BRUCE_ERR_BUSY;
    } else if (external_modules__gpio_blocked(wiring->rx) || external_modules__gpio_blocked(wiring->tx)) {
        return BRUCE_ERR_BUSY;
    }

    if (type != BRUCE_EXTERNAL_SPI) {
        cJSON *profile = external_modules__config_uart(port->name, wiring->rx, wiring->tx, wiring->baud);
        return profile != NULL ? external_modules__config_set(id, profile) : BRUCE_ERR_NO_MEMORY;
    }
    cJSON *profile = cJSON_CreateObject();
    if (cJSON_AddStringToObject(profile, "type", port->name) &&
        cJSON_AddNumberToObject(profile, "cs", wiring->cs) &&
        cJSON_AddNumberToObject(profile, "clock_khz", wiring->clock_khz) &&
        cJSON_AddNumberToObject(profile, "mode", wiring->mode) &&
        cJSON_AddNumberToObject(profile, "sck", wiring->sck) &&
        cJSON_AddNumberToObject(profile, "mosi", wiring->mosi) &&
        cJSON_AddNumberToObject(profile, "miso", wiring->miso))
        return external_modules__config_set(id, profile);
    cJSON_Delete(profile);
    return BRUCE_ERR_NO_MEMORY;
}

void external_modules__ports_init(void) {
    /* UART/SPI/CH9329 are each addressed by a fixed HAL name, so one instance of
     * each type registers (the first valid one); others stay saved but inactive. */
    external_config_entry_t entries[HAL_EXTERNAL_INSTANCES_MAX];
    size_t count = external_modules__config_list(entries, HAL_EXTERNAL_INSTANCES_MAX);
    size_t uart_extra = 0; /* how many additional UARTs (beyond "uart") are active */
    for (size_t e = 0; e < count; ++e) {
        external_port_t *port = NULL;
        bruce_external_port_t i = 0;
        for (size_t t = 0; t < sizeof(s_ports) / sizeof(s_ports[0]); ++t) {
            if (strcmp(entries[e].type, s_ports[t].name) == 0) {
                i = (bruce_external_port_t)t;
                port = &s_ports[t];
            }
        }
        bruce_external_port_wiring_t wiring;
        if (port == NULL || !external_modules__port_saved(entries[e].id, i, &wiring)) continue;

        if (i == BRUCE_EXTERNAL_SPI) {
            if (hal_device_find(port->name) != NULL) continue;
            const hal_device_t *bus = external_modules__spi_find_bus(wiring.sck, wiring.mosi, wiring.miso);
            if (bus == NULL) continue; /* the picked SPI bus is not registered */
            port->pins[0] = (hal_pin_map_t){.role = "cs", .pin = HAL_SOC_PIN_LOW(wiring.cs)};
            port->spi = (spi_device_interface_config_t){
                .clock_speed_hz = wiring.clock_khz * 1000, .mode = wiring.mode,
                .spics_io_num = wiring.cs, .queue_size = 1,
            };
            port->device = (hal_device_t){
                .name = port->name, .pins = port->pins, .pin_count = 1, .config = &port->spi,
                .bus = bus, .state = &port->state,
            };
            (void)hal__register_external(&port->device);
            continue;
        }

        /* UART family. A second "uart" instance lands in the extra pool under a
         * new name (uart2...) on its own controller; CH9329 stays a singleton. */
        external_port_t *slot = port;
        const char *name = port->name;
        if (i == BRUCE_EXTERNAL_UART && hal_device_find("uart") != NULL) {
            if (uart_extra >= EXTERNAL_UART_EXTRA) continue; /* no more extra slots */
            snprintf(s_uart_extra_names[uart_extra], sizeof(s_uart_extra_names[uart_extra]), "uart%u",
                     (unsigned)(uart_extra + 2));
            slot = &s_uart_extra[uart_extra];
            name = s_uart_extra_names[uart_extra];
        } else if (hal_device_find(name) != NULL) {
            continue; /* this type already active */
        }
        const hal_uart_config_t *preset_uart = external_ports__uart(external_ports__preset(i));
        if (preset_uart == NULL) continue; /* no usable board UART controller */
        int controller = external_modules__uart_claim(preset_uart->port);
        if (controller < 0) continue; /* no free UART controller */
        slot->pins[0] = (hal_pin_map_t){.role = "rx", .pin = HAL_SOC_PIN(wiring.rx)};
        slot->pins[1] = (hal_pin_map_t){.role = "tx", .pin = HAL_SOC_PIN(wiring.tx)};
        slot->uart = (hal_uart_config_t){
            .port = controller,
            .baud = wiring.baud,
            .reset_pins_on_close = true,
            .software = HAL_UART_IS_SOFT(controller),
        };
        slot->device = (hal_device_t){
            .name = name, .pins = slot->pins, .pin_count = 2, .config = &slot->uart, .state = &slot->state,
        };
        if (hal__register_external(&slot->device) == BRUCE_OK && slot != port) ++uart_extra;
    }
}

static bruce_result_t external_ports__ch9329_query(uart_port_t port) {
    /* CMD_GET_INFO, address 0. Adds the low byte of the preceding bytes as the checksum. */
    const uint8_t request[] = {0x57, 0xab, 0x00, 0x01, 0x00, 0x03};
    if (hal_uart_write(port, request, sizeof(request)) != (int)sizeof(request) ||
        !hal_uart_wait_tx_done(port, pdMS_TO_TICKS(100))) return BRUCE_ERR_IO;

    uint8_t reply[5 + UINT8_MAX + 1];
    size_t length = 0;
    int64_t deadline = esp_timer_get_time() + 500000;
    while (esp_timer_get_time() < deadline) {
        uint8_t byte;
        int count = hal_uart_read(port, &byte, 1, pdMS_TO_TICKS(20));
        if (count < 0) return BRUCE_ERR_IO;
        if (count == 0) continue;
        if (length == 0 && byte != 0x57) continue;
        if (length == 1 && byte != 0xab) {
            length = byte == 0x57 ? 1 : 0;
            continue;
        }
        reply[length++] = byte;
        if (length < 6 || length != (size_t)reply[4] + 6) continue;
        uint8_t checksum = 0;
        for (size_t i = 0; i + 1 < length; ++i) checksum += reply[i];
        if (reply[2] == 0 && reply[3] == 0x81 && reply[4] != 0 && checksum == byte) return BRUCE_OK;
        length = 0;
    }
    return BRUCE_ERR_TIMEOUT;
}

bruce_result_t external_modules__port_status(bruce_external_port_t type) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_CONFIG);
    if (result != BRUCE_OK) return result;
    external_port_t *port = external_ports__get(type);
    if (port == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!hal_device_ready(&port->device) || hal_device_find(port->name) != &port->device)
        return BRUCE_ERR_NOT_FOUND;

    if (type == BRUCE_EXTERNAL_SPI) {
        spi_device_handle_t handle;
        result = hal_spi_open(&port->device, &port->spi, &handle);
        if (result != BRUCE_OK) return result;
        return spi_bus_remove_device(handle) == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
    }
    if (!hal_uart_open(&port->device, 256)) return BRUCE_ERR_BUSY;
    result = type == BRUCE_EXTERNAL_CH9329 ? external_ports__ch9329_query(port->uart.port) : BRUCE_OK;
    hal_uart_close(&port->device);
    return result;
}
