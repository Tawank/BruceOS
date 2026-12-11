#include "port.h"

#include <stdarg.h>

#include "core_sdk/coprocessor.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"

static esp_loader_error_t flasher_port__result(bruce_result_t result) {
    if (result == BRUCE_OK) return ESP_LOADER_SUCCESS;
    return result == BRUCE_ERR_TIMEOUT ? ESP_LOADER_ERROR_TIMEOUT : ESP_LOADER_ERROR_FAIL;
}

static esp_loader_error_t flasher_port__init(esp_loader_port_t *port) {
    (void)port;
    return ESP_LOADER_SUCCESS;
}

static void flasher_port__enter_bootloader(esp_loader_port_t *port) {
    (void)port;
    (void)coprocessor__reset(true);
}

static void flasher_port__reset_target(esp_loader_port_t *port) {
    (void)port;
    (void)coprocessor__reset(false);
}

static void flasher_port__start_timer(esp_loader_port_t *port, uint32_t ms) {
    flasher_port_t *p = container_of(port, flasher_port_t, port);
    p->time_end = runtime__now() + ms;
}

static uint32_t flasher_port__remaining_time(esp_loader_port_t *port) {
    flasher_port_t *p = container_of(port, flasher_port_t, port);
    uint64_t now = runtime__now();
    return p->time_end > now ? (uint32_t)(p->time_end - now) : 0;
}

static void flasher_port__delay_ms(esp_loader_port_t *port, uint32_t ms) {
    (void)port;
    (void)runtime__delay(ms);
}

static void flasher_port__log(esp_loader_port_t *port, esp_loader_log_level_t level, const char *fmt,
                              va_list args) {
    (void)port;
    stdio__printf("%s", level == ESP_LOADER_LOG_LEVEL_ERROR ? "error: " : "");
    stdio__vprintf(fmt, args);
    stdio__printf("\n");
}

/* The transfer timeouts are the SDMMC driver's own. */
static esp_loader_error_t flasher_port__sdio_write(esp_loader_port_t *port, uint32_t function, uint32_t addr,
                                                   const uint8_t *data, uint16_t size, uint32_t timeout) {
    (void)port;
    (void)timeout;
    return flasher_port__result(coprocessor__sdio_write((uint8_t)function, addr, data, size));
}

static esp_loader_error_t flasher_port__sdio_read(esp_loader_port_t *port, uint32_t function, uint32_t addr,
                                                  uint8_t *data, uint16_t size, uint32_t timeout) {
    (void)port;
    (void)timeout;
    return flasher_port__result(coprocessor__sdio_read((uint8_t)function, addr, data, size));
}

static esp_loader_error_t flasher_port__sdio_card_init(esp_loader_port_t *port) {
    (void)port;
    return flasher_port__result(coprocessor__sdio_init());
}

const esp_loader_port_ops_t flasher_port_ops = {
    .init = flasher_port__init,
    .enter_bootloader = flasher_port__enter_bootloader,
    .reset_target = flasher_port__reset_target,
    .start_timer = flasher_port__start_timer,
    .remaining_time = flasher_port__remaining_time,
    .delay_ms = flasher_port__delay_ms,
    .log = flasher_port__log,
    .sdio_write = flasher_port__sdio_write,
    .sdio_read = flasher_port__sdio_read,
    .sdio_card_init = flasher_port__sdio_card_init,
};
