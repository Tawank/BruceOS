#include "hal_uart.h"

#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_rx.h"
#include "driver/rmt_tx.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "hal_gpio.h"
#include "hal_rmt.h"

/* ---- Hardware controllers ------------------------------------------------ */

/* Keep the port claimed until close finishes releasing its pins. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_claimed[UART_NUM_MAX];

static void hal_uart__release(uart_port_t port) {
    portENTER_CRITICAL(&s_mux);
    s_claimed[port] = false;
    portEXIT_CRITICAL(&s_mux);
}

static bool hal_uart__open_hw(const hal_device_t *device, const hal_uart_config_t *uart, int rx_buffer) {
    int rx = hal_pin_soc_gpio(hal_device_pin(device, "rx"));
    const hal_pin_t *tx_pin = hal_device_pin(device, "tx");
    int tx = hal_pin_soc_gpio(tx_pin);
    if (rx < 0 || (tx_pin != NULL && tx < 0)) return false;
    uart_config_t config = {
        .baud_rate = (int)uart->baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    uart_port_t port = (uart_port_t)uart->port;
    portENTER_CRITICAL(&s_mux);
    bool available = !s_claimed[port];
    if (available) s_claimed[port] = true;
    portEXIT_CRITICAL(&s_mux);
    if (!available) return false;
    if (uart_driver_install(port, rx_buffer, 0, 0, NULL, 0) != ESP_OK) {
        hal_uart__release(port);
        return false;
    }
    if (uart_param_config(port, &config) == ESP_OK &&
        uart_set_pin(port, tx < 0 ? UART_PIN_NO_CHANGE : tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) == ESP_OK)
        return true;
    uart_driver_delete(port);
    hal_uart__release(port);
    return false;
}

/* ---- Software (RMT bit-bang) UARTs --------------------------------------- */

/* A higher resolution than IR needs: at 9600..115200 baud the bit period is
 * a few hundred down to ~17 ticks, enough for the +-5% a UART tolerates. */
#define SOFT_UART__RES_HZ 2000000u
#define SOFT_UART__SYMBOLS 64   /* RMT receive buffer, in symbols. Matches IR. */
#define SOFT_UART__FRAME_BITS 10 /* start + 8 data + stop (8N1). */
#define SOFT_UART__TX_SYMBOLS (SOFT_UART__FRAME_BITS / 2) /* 2 bit-cells per symbol. */
#define SOFT_UART__TX_TIMEOUT_MS 200
#define SOFT_UART__RX_STACK 3072

typedef struct {
    bool open;
    int rx_gpio;
    int tx_gpio;
    uint32_t baud;
    rmt_channel_handle_t tx_channel;
    rmt_encoder_handle_t tx_encoder;
    rmt_channel_handle_t rx_channel;
    QueueHandle_t rx_done;         /* rmt_rx_done_event_data_t from the ISR. */
    rmt_symbol_word_t *rx_symbols; /* Receive buffer the RMT fills (internal RAM). */
    StreamBufferHandle_t rx_stream; /* Decoded bytes, drained by hal_uart_read. */
    TaskHandle_t rx_task;
    volatile bool running;
} soft_uart_t;

static soft_uart_t s_soft[HAL_SOFT_UART_MAX];

static soft_uart_t *hal_uart__soft(int port) {
    int index = port - HAL_SOFT_UART_BASE;
    if (index < 0 || index >= HAL_SOFT_UART_MAX) return NULL;
    soft_uart_t *soft = &s_soft[index];
    return soft->open ? soft : NULL;
}

static uint32_t hal_uart__ticks_per_bit(uint32_t baud) {
    if (baud == 0) baud = 9600;
    return (SOFT_UART__RES_HZ + baud / 2) / baud;
}

/* A UART byte, LSB first, framed 8N1, as 5 RMT symbols of two bit-cells each:
 * start(0), d0..d7, stop(1). eot_level then holds the line idle-high. */
static void hal_uart__encode(uint8_t byte, uint32_t tpb, rmt_symbol_word_t out[SOFT_UART__TX_SYMBOLS]) {
    uint16_t bits = (uint16_t)(0x200u | ((uint16_t)byte << 1)); /* bit0 start=0, bit9 stop=1. */
    for (int i = 0; i < SOFT_UART__TX_SYMBOLS; ++i) {
        out[i].duration0 = tpb;
        out[i].level0 = (bits >> (2 * i)) & 1u;
        out[i].duration1 = tpb;
        out[i].level1 = (bits >> (2 * i + 1)) & 1u;
    }
}

static int hal_uart__soft_write(soft_uart_t *soft, const uint8_t *data, size_t length) {
    if (soft->tx_channel == NULL) return -1;
    uint32_t tpb = hal_uart__ticks_per_bit(soft->baud);
    rmt_transmit_config_t config = {.loop_count = 0, .flags.eot_level = 1};
    for (size_t i = 0; i < length; ++i) {
        rmt_symbol_word_t symbols[SOFT_UART__TX_SYMBOLS];
        hal_uart__encode(data[i], tpb, symbols);
        if (rmt_transmit(soft->tx_channel, soft->tx_encoder, symbols, sizeof(symbols), &config) != ESP_OK ||
            rmt_tx_wait_all_done(soft->tx_channel, SOFT_UART__TX_TIMEOUT_MS) != ESP_OK)
            return (int)i;
    }
    return (int)length;
}

/* Expand one measured RMT level-run into bits and feed a byte framer. The run
 * is `count` cells of `level`; a batch starts idle-high, so the first falling
 * edge is a start bit. A completed byte goes straight to the receive stream. */
typedef struct {
    int state;    /* -1 idle, else number of data bits taken so far. */
    uint8_t value;
} soft_uart_framer_t;

static void hal_uart__feed(soft_uart_t *soft, soft_uart_framer_t *framer, int level, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (framer->state < 0) {
            if (level == 0) {
                framer->state = 0; /* start bit seen. */
                framer->value = 0;
            }
        } else if (framer->state < 8) {
            if (level) framer->value |= (uint8_t)(1u << framer->state);
            framer->state++;
        } else {
            if (level) { /* valid stop bit: keep the byte, else drop (framing error). */
                uint8_t byte = framer->value;
                (void)xStreamBufferSend(soft->rx_stream, &byte, 1, 0);
            }
            framer->state = -1;
        }
    }
}

static void hal_uart__decode(soft_uart_t *soft, const rmt_symbol_word_t *symbols, size_t count) {
    uint32_t tpb = hal_uart__ticks_per_bit(soft->baud);
    soft_uart_framer_t framer = {.state = -1};
    for (size_t i = 0; i < count; ++i) {
        uint32_t n0 = (symbols[i].duration0 + tpb / 2) / tpb;
        uint32_t n1 = (symbols[i].duration1 + tpb / 2) / tpb;
        if (symbols[i].duration0 != 0 && n0 == 0) n0 = 1;
        hal_uart__feed(soft, &framer, symbols[i].level0, n0);
        /* duration1 == 0 marks the end of the frame (RMT stopped on idle). */
        if (symbols[i].duration1 == 0) break;
        hal_uart__feed(soft, &framer, symbols[i].level1, n1 == 0 ? 1 : n1);
    }
    /* A final run of idle-high bits (the stop bit) closes the last byte. */
    hal_uart__feed(soft, &framer, 1, 2);
}

static bool hal_uart__rx_arm(soft_uart_t *soft) {
    uint32_t bit_ns = 1000000000u / (soft->baud ? soft->baud : 9600u);
    rmt_receive_config_t config = {
        .signal_range_min_ns = bit_ns / 4u,
        /* End a batch only after a real gap: longer than any within-byte high
         * run (up to 9 bits), so bytes are never split mid-frame. */
        .signal_range_max_ns = bit_ns * 19u / 2u,
    };
    return rmt_receive(soft->rx_channel, soft->rx_symbols, SOFT_UART__SYMBOLS * sizeof(*soft->rx_symbols),
                       &config) == ESP_OK;
}

static bool hal_uart__rx_done(rmt_channel_handle_t channel, const rmt_rx_done_event_data_t *event,
                              void *user_data) {
    (void)channel;
    BaseType_t wake = pdFALSE;
    xQueueSendFromISR((QueueHandle_t)user_data, event, &wake);
    return wake == pdTRUE;
}

static void hal_uart__rx_task(void *context) {
    soft_uart_t *soft = context;
    if (!hal_uart__rx_arm(soft)) {
        soft->rx_task = NULL;
        vTaskDelete(NULL);
        return;
    }
    while (soft->running) {
        rmt_rx_done_event_data_t event;
        if (xQueueReceive(soft->rx_done, &event, portMAX_DELAY) != pdTRUE) continue;
        if (!soft->running) break;
        hal_uart__decode(soft, event.received_symbols, event.num_symbols);
        if (!hal_uart__rx_arm(soft)) break;
    }
    soft->rx_task = NULL;
    vTaskDelete(NULL);
}

static void hal_uart__close_soft(soft_uart_t *soft) {
    soft->running = false;
    if (soft->rx_channel != NULL) (void)rmt_disable(soft->rx_channel);
    if (soft->rx_done != NULL) {
        rmt_rx_done_event_data_t wake = {0}; /* Release a task blocked on the queue. */
        (void)xQueueSend(soft->rx_done, &wake, 0);
    }
    /* Let the receive task observe !running and delete itself before freeing. */
    for (int i = 0; i < 100 && soft->rx_task != NULL; ++i) vTaskDelay(pdMS_TO_TICKS(1));
    if (soft->rx_channel != NULL) (void)rmt_del_channel(soft->rx_channel);
    if (soft->tx_channel != NULL) {
        (void)rmt_disable(soft->tx_channel);
        (void)rmt_del_channel(soft->tx_channel);
    }
    if (soft->tx_encoder != NULL) (void)rmt_del_encoder(soft->tx_encoder);
    if (soft->rx_done != NULL) vQueueDelete(soft->rx_done);
    if (soft->rx_stream != NULL) vStreamBufferDelete(soft->rx_stream);
    heap_caps_free(soft->rx_symbols);
    int rx = soft->rx_gpio, tx = soft->tx_gpio;
    *soft = (soft_uart_t){0};
    if (rx >= 0) gpio_reset_pin(rx);
    if (tx >= 0) gpio_reset_pin(tx);
}

static bool hal_uart__open_soft(const hal_device_t *device, const hal_uart_config_t *uart, int rx_buffer) {
    int index = (int)uart->port - HAL_SOFT_UART_BASE;
    if (index < 0 || index >= HAL_SOFT_UART_MAX) return false;
    soft_uart_t *soft = &s_soft[index];
    bool available;
    portENTER_CRITICAL(&s_mux);
    available = !soft->open;
    if (available) soft->open = true;
    portEXIT_CRITICAL(&s_mux);
    if (!available) return false;

    const hal_pin_t *tx_pin = hal_device_pin(device, "tx");
    *soft = (soft_uart_t){
        .open = true,
        .rx_gpio = hal_pin_soc_gpio(hal_device_pin(device, "rx")),
        .tx_gpio = tx_pin != NULL ? hal_pin_soc_gpio(tx_pin) : -1,
        .baud = uart->baud ? uart->baud : 9600u,
    };
    if (soft->rx_gpio < 0 && soft->tx_gpio < 0) {
        soft->open = false;
        return false;
    }

    esp_err_t error = ESP_OK;
    if (soft->tx_gpio >= 0) {
        rmt_tx_channel_config_t config = {
            .gpio_num = soft->tx_gpio,
            .clk_src = RMT_CLK_SRC_DEFAULT,
            .resolution_hz = SOFT_UART__RES_HZ,
            .mem_block_symbols = SOFT_UART__SYMBOLS,
            .trans_queue_depth = 4,
        };
        rmt_copy_encoder_config_t encoder = {};
        error = hal_rmt_new_tx_channel(&config, &soft->tx_channel);
        if (error == ESP_OK) error = rmt_new_copy_encoder(&encoder, &soft->tx_encoder);
        if (error == ESP_OK) error = rmt_enable(soft->tx_channel);
    }
    if (error == ESP_OK && soft->rx_gpio >= 0) {
        soft->rx_stream = xStreamBufferCreate(rx_buffer > 0 ? (size_t)rx_buffer : 256u, 1);
        soft->rx_done = xQueueCreate(4, sizeof(rmt_rx_done_event_data_t));
        soft->rx_symbols = heap_caps_calloc(SOFT_UART__SYMBOLS, sizeof(*soft->rx_symbols),
                                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (soft->rx_stream == NULL || soft->rx_done == NULL || soft->rx_symbols == NULL) {
            error = ESP_ERR_NO_MEM;
        } else {
            rmt_rx_channel_config_t config = {
                .gpio_num = soft->rx_gpio,
                .clk_src = RMT_CLK_SRC_DEFAULT,
                .resolution_hz = SOFT_UART__RES_HZ,
                .mem_block_symbols = SOFT_UART__SYMBOLS,
            };
            rmt_rx_event_callbacks_t callbacks = {.on_recv_done = hal_uart__rx_done};
            error = hal_rmt_new_rx_channel(&config, &soft->rx_channel);
            if (error == ESP_OK)
                error = rmt_rx_register_event_callbacks(soft->rx_channel, &callbacks, soft->rx_done);
            if (error == ESP_OK) error = rmt_enable(soft->rx_channel);
            if (error == ESP_OK) {
                soft->running = true;
                if (xTaskCreate(hal_uart__rx_task, "soft_uart", SOFT_UART__RX_STACK, soft,
                                tskIDLE_PRIORITY + 2, &soft->rx_task) != pdPASS)
                    error = ESP_ERR_NO_MEM;
            }
        }
    }
    if (error != ESP_OK) {
        hal_uart__close_soft(soft);
        return false;
    }
    return true;
}

/* ---- Dispatch ------------------------------------------------------------ */

bool hal_uart_open(const hal_device_t *device, int rx_buffer) {
    const hal_uart_config_t *uart = device != NULL ? device->config : NULL;
    if (uart == NULL) return false;
    if (uart->software) return hal_uart__open_soft(device, uart, rx_buffer);
    if (uart->port >= UART_NUM_MAX) return false;
    return hal_uart__open_hw(device, uart, rx_buffer);
}

void hal_uart_close(const hal_device_t *device) {
    const hal_uart_config_t *uart = device->config;
    if (uart->software) {
        soft_uart_t *soft = hal_uart__soft(uart->port);
        if (soft != NULL) hal_uart__close_soft(soft);
        return;
    }
    uart_port_t port = (uart_port_t)uart->port;
    uart_driver_delete(port);
    if (uart->reset_pins_on_close) {
        int rx = hal_pin_soc_gpio(hal_device_pin(device, "rx"));
        int tx = hal_pin_soc_gpio(hal_device_pin(device, "tx"));
        if (rx >= 0) gpio_reset_pin(rx);
        if (tx >= 0) gpio_reset_pin(tx);
    }
    hal_uart__release(port);
}

int hal_uart_read(int port, void *buffer, size_t length, TickType_t ticks_to_wait) {
    if (HAL_UART_IS_SOFT(port)) {
        soft_uart_t *soft = hal_uart__soft(port);
        if (soft == NULL || soft->rx_stream == NULL) return -1;
        return (int)xStreamBufferReceive(soft->rx_stream, buffer, length, ticks_to_wait);
    }
    return uart_read_bytes((uart_port_t)port, buffer, length, ticks_to_wait);
}

int hal_uart_write(int port, const void *data, size_t length) {
    if (HAL_UART_IS_SOFT(port)) {
        soft_uart_t *soft = hal_uart__soft(port);
        if (soft == NULL) return -1;
        return hal_uart__soft_write(soft, data, length);
    }
    return uart_write_bytes((uart_port_t)port, data, length);
}

bool hal_uart_wait_tx_done(int port, TickType_t ticks_to_wait) {
    if (HAL_UART_IS_SOFT(port)) return hal_uart__soft(port) != NULL; /* writes are synchronous. */
    return uart_wait_tx_done((uart_port_t)port, ticks_to_wait) == ESP_OK;
}

bool hal_uart_set_baudrate(int port, uint32_t baud) {
    if (HAL_UART_IS_SOFT(port)) {
        soft_uart_t *soft = hal_uart__soft(port);
        if (soft == NULL) return false;
        soft->baud = baud ? baud : 9600u; /* Next arm/transmit uses the new period. */
        return true;
    }
    return uart_set_baudrate((uart_port_t)port, baud) == ESP_OK;
}

void hal_uart_flush_input(int port) {
    if (HAL_UART_IS_SOFT(port)) {
        soft_uart_t *soft = hal_uart__soft(port);
        if (soft != NULL && soft->rx_stream != NULL) (void)xStreamBufferReset(soft->rx_stream);
        return;
    }
    (void)uart_flush_input((uart_port_t)port);
}
