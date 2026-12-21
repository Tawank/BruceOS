#include "hal_uart.h"

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "hal_gpio.h"

/* Keep the port claimed until close finishes releasing its pins. */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_claimed[UART_NUM_MAX];

static void hal_uart__release(uart_port_t port) {
    portENTER_CRITICAL(&s_mux);
    s_claimed[port] = false;
    portEXIT_CRITICAL(&s_mux);
}

bool hal_uart_open(const hal_device_t *device, int rx_buffer) {
    const hal_uart_config_t *uart = device != NULL ? device->config : NULL;
    if (uart == NULL || uart->port >= UART_NUM_MAX) return false;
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
    hal_uart_close(device);
    return false;
}

void hal_uart_close(const hal_device_t *device) {
    const hal_uart_config_t *uart = device->config;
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
