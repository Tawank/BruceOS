#include "hal_uart.h"

#include "hal_gpio.h"

bool hal_uart_open(const hal_device_t *device, int rx_buffer) {
    const hal_uart_config_t *uart = device != NULL ? device->config : NULL;
    if (uart == NULL) return false;
    int rx = hal_pin_soc_gpio(hal_device_pin(device, "rx"));
    int tx = hal_pin_soc_gpio(hal_device_pin(device, "tx"));
    uart_config_t config = {
        .baud_rate = (int)uart->baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    uart_port_t port = (uart_port_t)uart->port;
    if (rx < 0 || tx < 0 || uart_driver_install(port, rx_buffer, 0, 0, NULL, 0) != ESP_OK) return false;
    if (uart_param_config(port, &config) == ESP_OK && uart_set_pin(port, tx, rx, -1, -1) == ESP_OK)
        return true;
    uart_driver_delete(port);
    return false;
}
