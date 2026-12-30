#include "external_modules.h"

#include <string.h>

#include "core/gps/gps.h"
#include "core_sdk/external_modules.h"
#include "core_sdk/permission.h"
#include "hal/hal_uart.h"
#include "hal/hal_gpio.h"

#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"

typedef struct {
    hal_uart_config_t uart;
    hal_pin_map_t pins[2];
    hal_device_state_t state;
    hal_device_t device;
} gps_external_device_t;

static gps_external_device_t s_external;

static const hal_uart_config_t *external_modules__gps_uart(void) {
    const hal_wiring_preset_t *preset = hal__wiring_preset("gps", 0);
    const hal_uart_config_t *uart = preset != NULL ? preset->config : NULL;
#if defined(CONFIG_ESP_CONSOLE_UART_NUM) && CONFIG_ESP_CONSOLE_UART_NUM >= 0
    if (uart != NULL && uart->port == CONFIG_ESP_CONSOLE_UART_NUM) return NULL;
#endif
    return uart;
}

static void external_modules__describe_gps(gps_external_device_t *external, const bruce_gps_wiring_t *wiring,
                                           int controller) {
    external->uart = *external_modules__gps_uart();
    external->uart.port = controller;
    external->uart.baud = wiring->baud;
    external->uart.reset_pins_on_close = true;
    external->uart.software = HAL_UART_IS_SOFT(controller);
    external->pins[0] = (hal_pin_map_t){.role = "rx", .pin = HAL_SOC_PIN(wiring->rx)};
    if (wiring->tx >= 0)
        external->pins[1] = (hal_pin_map_t){.role = "tx", .pin = HAL_SOC_PIN(wiring->tx)};
    external->device = (hal_device_t){
        .name = "gps",
        .pins = external->pins,
        .pin_count = wiring->tx < 0 ? 1 : 2,
        .config = &external->uart,
        .state = &external->state,
    };
}

const char *external_modules__gps_preset(bruce_gps_wiring_t *out) {
    const hal_uart_config_t *uart = external_modules__gps_uart();
    if (uart == NULL) return NULL;
    const hal_wiring_preset_t *preset = hal__wiring_preset("gps", 0);
    int rx = hal_pin_soc_gpio(hal__wiring_pin(preset, "rx"));
    int tx = hal_pin_soc_gpio(hal__wiring_pin(preset, "tx"));
    if (rx < 0 || tx < 0) return NULL;
    if (out != NULL) *out = (bruce_gps_wiring_t){rx, tx, (int)uart->baud};
    return preset->label;
}

static bool external_modules__gps_wiring_valid(const bruce_gps_wiring_t *wiring) {
    return wiring != NULL && external_modules__gps_uart() != NULL && GPIO_IS_VALID_GPIO(wiring->rx) &&
           (wiring->tx == -1 || (GPIO_IS_VALID_OUTPUT_GPIO(wiring->tx) && wiring->rx != wiring->tx)) &&
           wiring->baud >= 1200 && wiring->baud <= 460800;
}

bool external_modules__gps_saved(const char *id, bruce_gps_wiring_t *out) {
    if (id == NULL || out == NULL || external_modules__gps_preset(NULL) == NULL) return false;
    cJSON *profile = external_modules__config_get(id);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(profile, "type"));
    bruce_gps_wiring_t wiring;
    bool valid = type != NULL && strcmp(type, "gps") == 0 &&
                 external_modules__config_int(profile, "rx", &wiring.rx) &&
                 external_modules__config_int(profile, "tx", &wiring.tx) &&
                 external_modules__config_int(profile, "baud", &wiring.baud) &&
                 external_modules__gps_wiring_valid(&wiring) &&
                 !external_modules__gpio_blocked(wiring.rx) && !external_modules__gpio_blocked(wiring.tx);
    cJSON_Delete(profile);
    if (!valid) return false;
    *out = wiring;
    return true;
}

bruce_result_t external_modules__gps_save(const char *id, const bruce_gps_wiring_t *wiring) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_CONFIG);
    if (permission != BRUCE_OK) return permission;
    if (id == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (external_modules__gps_preset(NULL) == NULL) return BRUCE_ERR_UNSUPPORTED;
    if (wiring != NULL && !external_modules__gps_wiring_valid(wiring)) return BRUCE_ERR_INVALID_ARGUMENT;
    if (wiring != NULL && (external_modules__gpio_blocked(wiring->rx) ||
                           external_modules__gpio_blocked(wiring->tx))) return BRUCE_ERR_BUSY;
    cJSON *profile = wiring != NULL ? external_modules__config_uart("gps", wiring->rx, wiring->tx, wiring->baud) : NULL;
    if (wiring != NULL && profile == NULL) return BRUCE_ERR_NO_MEMORY;
    return external_modules__config_set(id, profile);
}

void external_modules__gps_init(void) {
    /* GPS is addressed by the fixed HAL name "gps"; register the first valid
     * saved instance (any others stay saved but inactive). */
    external_config_entry_t entries[HAL_EXTERNAL_INSTANCES_MAX];
    size_t count = external_modules__config_list(entries, HAL_EXTERNAL_INSTANCES_MAX);
    for (size_t i = 0; i < count; ++i) {
        bruce_gps_wiring_t wiring;
        if (strcmp(entries[i].type, "gps") != 0 ||
            !external_modules__gps_saved(entries[i].id, &wiring))
            continue;
        int controller = external_modules__uart_claim(external_modules__gps_uart()->port);
        if (controller < 0) continue; /* no free UART controller */
        external_modules__describe_gps(&s_external, &wiring, controller);
        if (hal__register_external(&s_external.device) == BRUCE_OK) return;
    }
}

bruce_result_t external_modules__gps_test(const bruce_gps_wiring_t *wiring) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_CONFIG);
    if (permission != BRUCE_OK) return permission;
    if (!external_modules__gps_wiring_valid(wiring)) return BRUCE_ERR_INVALID_ARGUMENT;
    if (external_modules__gpio_blocked(wiring->rx) || external_modules__gpio_blocked(wiring->tx))
        return BRUCE_ERR_BUSY;
    const hal_pin_t rx = HAL_SOC_PIN(wiring->rx);
    const hal_pin_t tx = HAL_SOC_PIN(wiring->tx);
    const hal_device_t *gps = hal_device_find("gps");
    const hal_device_t *rx_owner = hal__pin_owner(&rx);
    const hal_device_t *tx_owner = wiring->tx >= 0 ? hal__pin_owner(&tx) : NULL;
    if ((rx_owner != NULL && rx_owner != gps) || (tx_owner != NULL && tx_owner != gps)) return BRUCE_ERR_BUSY;
    gps_external_device_t candidate = {0};
    external_modules__describe_gps(&candidate, wiring, external_modules__gps_uart()->port);
    if (!hal_uart_open(&candidate.device, 1024)) return BRUCE_ERR_BUSY;
    gps_line_buffer_t frame = {0};
    gps_parser_t parser = {0};
    bool receiving = false;
    int64_t deadline = esp_timer_get_time() + 4000000;
    while (!receiving && esp_timer_get_time() < deadline) {
        uint8_t bytes[128];
        int count = hal_uart_read(candidate.uart.port, bytes, sizeof(bytes), pdMS_TO_TICKS(100));
        for (int i = 0; i < count && !receiving; ++i) {
            bool position;
            receiving = gps__frame(&frame, (char)bytes[i]) &&
                        gps__parse_sentence(frame.line, &parser, &position);
        }
    }
    hal_uart_close(&candidate.device);
    return receiving ? BRUCE_OK : BRUCE_ERR_TIMEOUT;
}
