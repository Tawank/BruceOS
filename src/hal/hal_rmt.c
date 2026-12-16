#include "hal_rmt.h"

#include <stdbool.h>

#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/semphr.h"
#include "freertos/task.h"

/* Core 0: the one boot runs on, so a channel made at boot is there too. */
#define HAL_RMT__CORE 0
/* Enough for the driver's allocation and an error log. */
#define HAL_RMT__STACK 3072

typedef struct {
    bool tx;
    const void *config;
    rmt_channel_handle_t *out_channel;
    esp_err_t result;
    SemaphoreHandle_t done;
} hal_rmt__request_t;

static void hal_rmt__make(void *context) {
    hal_rmt__request_t *request = context;
    request->result = request->tx ? rmt_new_tx_channel(request->config, request->out_channel)
                                  : rmt_new_rx_channel(request->config, request->out_channel);
    xSemaphoreGive(request->done);
    vTaskDelete(NULL);
}

/* In a short task pinned to HAL_RMT__CORE: a task not pinned may move to
 * the other core between any check of where it runs and the allocation. */
static esp_err_t hal_rmt__on_core(hal_rmt__request_t *request) {
    /* A semaphore, not a task notification: the caller's may be in use. */
    StaticSemaphore_t done;
    request->done = xSemaphoreCreateBinaryStatic(&done);
    if (xTaskCreatePinnedToCore(
            hal_rmt__make, "hal_rmt", HAL_RMT__STACK, request, uxTaskPriorityGet(NULL), NULL, HAL_RMT__CORE
        ) != pdPASS) {
        vSemaphoreDelete(request->done);
        return ESP_ERR_NO_MEM;
    }
    (void)xSemaphoreTake(request->done, portMAX_DELAY);
    vSemaphoreDelete(request->done);
    return request->result;
}

esp_err_t hal_rmt_new_tx_channel(const rmt_tx_channel_config_t *config, rmt_channel_handle_t *out_channel) {
    hal_rmt__request_t request = {.tx = true, .config = config, .out_channel = out_channel};
    return hal_rmt__on_core(&request);
}

esp_err_t hal_rmt_new_rx_channel(const rmt_rx_channel_config_t *config, rmt_channel_handle_t *out_channel) {
    hal_rmt__request_t request = {.tx = false, .config = config, .out_channel = out_channel};
    return hal_rmt__on_core(&request);
}
