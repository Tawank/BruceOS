#include "rmt_ir.h"

#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_rx.h"
#include "driver/rmt_tx.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h" // IWYU pragma: keep
#include "freertos/queue.h"
#include "hal/hal_gpio.h"
#include "hal/hal_rmt.h"
#include "hal/hal_ir.h"

#define RMT_IR__RESOLUTION_HZ 1000000u
#define RMT_IR__TX_TIMEOUT_MS 5000

static bruce_result_t rmt_ir__result(esp_err_t error) {
    if (error == ESP_OK) return BRUCE_OK;
    if (error == ESP_ERR_INVALID_ARG) return BRUCE_ERR_INVALID_ARGUMENT;
    if (error == ESP_ERR_NO_MEM) return BRUCE_ERR_NO_MEMORY;
    if (error == ESP_ERR_NOT_FOUND) return BRUCE_ERR_BUSY;
    if (error == ESP_ERR_INVALID_STATE) return BRUCE_ERR_INVALID_STATE;
    if (error == ESP_ERR_TIMEOUT) return BRUCE_ERR_TIMEOUT;
    if (error == ESP_ERR_NOT_SUPPORTED) return BRUCE_ERR_UNSUPPORTED;
    return BRUCE_ERR_IO;
}

static int rmt_ir__pin(const hal_device_t *device, const char *role) {
    return hal_pin_soc_gpio(hal_device_pin(device, role));
}

static bruce_result_t rmt_ir__probe(const hal_device_t *device) {
    return rmt_ir__pin(device, "tx") >= 0 || rmt_ir__pin(device, "rx") >= 0 ? BRUCE_OK
                                                                            : BRUCE_ERR_INVALID_ARGUMENT;
}

/* The channels exist only while in use: the RMT has few, and apps, LED
 * strips and the CC1101 take them too. */
static bruce_result_t rmt_ir__transmit(
    const hal_device_t *device, const rmt_symbol_word_t *symbols, size_t count, uint32_t carrier_hz,
    float duty_cycle, uint8_t repeats
) {
    int pin = rmt_ir__pin(device, "tx");
    if (pin < 0) return BRUCE_ERR_UNSUPPORTED;
    rmt_channel_handle_t channel = NULL;
    rmt_encoder_handle_t encoder = NULL;
    rmt_tx_channel_config_t channel_config = {
        .gpio_num = pin,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_IR__RESOLUTION_HZ,
        .mem_block_symbols = 64,
        .trans_queue_depth = 1,
    };
    esp_err_t error = hal_rmt_new_tx_channel(&channel_config, &channel);
    if (error != ESP_OK) return rmt_ir__result(error);

    rmt_copy_encoder_config_t encoder_config = {};
    error = rmt_new_copy_encoder(&encoder_config, &encoder);
    if (error == ESP_OK && carrier_hz != 0) {
        rmt_carrier_config_t carrier = {
            .frequency_hz = carrier_hz,
            .duty_cycle = duty_cycle,
        };
        error = rmt_apply_carrier(channel, &carrier);
    }
    if (error == ESP_OK) error = rmt_enable(channel);

    rmt_transmit_config_t transmit_config = {.loop_count = 0};
    for (uint16_t send = 0; error == ESP_OK && send <= repeats; ++send) {
        error = rmt_transmit(channel, encoder, symbols, count * sizeof(*symbols), &transmit_config);
        if (error == ESP_OK) error = rmt_tx_wait_all_done(channel, RMT_IR__TX_TIMEOUT_MS);
    }

    (void)rmt_disable(channel);
    (void)rmt_del_channel(channel);
    if (encoder != NULL) (void)rmt_del_encoder(encoder);
    gpio_set_level(pin, 0);
    return rmt_ir__result(error);
}

static bool
rmt_ir__rx_done(rmt_channel_handle_t channel, const rmt_rx_done_event_data_t *event, void *user_data) {
    (void)channel;
    BaseType_t wake = pdFALSE;
    xQueueSendFromISR((QueueHandle_t)user_data, event, &wake);
    return wake == pdTRUE;
}

static bruce_result_t rmt_ir__receive(
    const hal_device_t *device, uint32_t timeout_ms, rmt_symbol_word_t *out_symbols, size_t capacity,
    size_t *out_count
) {
    int pin = rmt_ir__pin(device, "rx");
    if (pin < 0) return BRUCE_ERR_UNSUPPORTED;
    QueueHandle_t queue = xQueueCreate(1, sizeof(rmt_rx_done_event_data_t));
    if (queue == NULL) return BRUCE_ERR_NO_MEMORY;
    rmt_channel_handle_t channel = NULL;
    rmt_rx_channel_config_t channel_config = {
        .gpio_num = pin,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_IR__RESOLUTION_HZ,
        .mem_block_symbols = 64,
        .flags.invert_in = true,
    };
    esp_err_t error = hal_rmt_new_rx_channel(&channel_config, &channel);
    rmt_rx_event_callbacks_t callbacks = {.on_recv_done = rmt_ir__rx_done};
    if (error == ESP_OK) error = rmt_rx_register_event_callbacks(channel, &callbacks, queue);
    if (error == ESP_OK) error = rmt_enable(channel);
    rmt_receive_config_t receive_config = {
        .signal_range_min_ns = 3000,
        .signal_range_max_ns = 15000000,
    };
    if (error == ESP_OK)
        error = rmt_receive(channel, out_symbols, capacity * sizeof(*out_symbols), &receive_config);
    bruce_result_t result = rmt_ir__result(error);

    rmt_rx_done_event_data_t event = {0};
    if (result == BRUCE_OK) {
        if (xQueueReceive(queue, &event, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) result = BRUCE_ERR_TIMEOUT;
        else if (event.num_symbols >= capacity) result = BRUCE_ERR_RESOURCE_LIMIT;
        else *out_count = event.num_symbols;
    }
    if (channel != NULL) {
        (void)rmt_disable(channel);
        (void)rmt_del_channel(channel);
    }
    vQueueDelete(queue);
    return result;
}

static const hal_ir_api_t rmt_ir__api = {.transmit = rmt_ir__transmit, .receive = rmt_ir__receive};

const hal_driver_t rmt_ir_driver = {
    .name = "rmt-ir",
    .class_id = HAL_CLASS_IR,
    .probe = rmt_ir__probe,
    .api = &rmt_ir__api,
};
