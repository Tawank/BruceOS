#include "external_modules.h"

#include <stdio.h>
#include <string.h>

#include "hal/hal_gpio.h"
#include "hal/hal_uart.h"
#include "esp_private/esp_gpio_reserve.h"
#include "driver/gpio.h"
#include "sdkconfig.h"

/* UART controllers are a limited, pooled resource (the console's is reserved).
 * Each active UART-family device (gps/uart/ch9329) claims one at init, so a
 * second UART lands on a free controller instead of colliding with the first.
 * Once the hardware controllers run out, further UARTs overflow onto software
 * (RMT bit-bang) ports, whose ids run past UART_NUM_MAX (see HAL_SOFT_UART). */
static bool s_uart_claimed[UART_NUM_MAX];
static bool s_uart_soft_claimed[HAL_SOFT_UART_MAX];

void external_modules__uart_pool_reset(void) {
    for (int i = 0; i < UART_NUM_MAX; ++i) s_uart_claimed[i] = false;
    for (int i = 0; i < HAL_SOFT_UART_MAX; ++i) s_uart_soft_claimed[i] = false;
#if defined(CONFIG_ESP_CONSOLE_UART_NUM) && CONFIG_ESP_CONSOLE_UART_NUM >= 0
    if (CONFIG_ESP_CONSOLE_UART_NUM < UART_NUM_MAX) s_uart_claimed[CONFIG_ESP_CONSOLE_UART_NUM] = true;
#endif
}

int external_modules__uart_claim(int preferred) {
    if (preferred >= 0 && preferred < UART_NUM_MAX && !s_uart_claimed[preferred]) {
        s_uart_claimed[preferred] = true;
        return preferred;
    }
    for (int i = 0; i < UART_NUM_MAX; ++i)
        if (!s_uart_claimed[i]) {
            s_uart_claimed[i] = true;
            return i;
        }
    for (int i = 0; i < HAL_SOFT_UART_MAX; ++i)
        if (!s_uart_soft_claimed[i]) {
            s_uart_soft_claimed[i] = true;
            return HAL_SOFT_UART_BASE + i;
        }
    return -1;
}

bool external_modules__board_owns_gpio(int gpio) {
    if (gpio < 0) return false;
    const hal_pin_t pin = HAL_SOC_PIN(gpio);
    const hal_device_t *owner = hal__pin_owner(&pin);
    for (size_t i = 0; i < hal_board.device_count; ++i) {
        if (hal_board.devices[i] == owner) return true;
    }
    return false;
}

bool external_modules__gpio_blocked(int gpio) {
    if (gpio < 0) return false;
    const hal_pin_t pin = HAL_SOC_PIN(gpio);
    return external_modules__board_owns_gpio(gpio) ||
           (hal__pin_owner(&pin) == NULL && esp_gpio_is_reserved(UINT64_C(1) << gpio));
}

size_t external_modules__pins(bruce_external_pin_info_t *out, size_t capacity) {
    if (out == NULL) return 0;
    size_t count = 0;
    for (size_t i = 0; i < hal_board.wiring_count && count < capacity; ++i) {
        const hal_wiring_preset_t *preset = &hal_board.wiring[i];
        for (size_t j = 0; j < preset->pin_count && count < capacity; ++j) {
            const hal_pin_t *pin = &preset->pins[j].pin;
            char label[BRUCE_EXTERNAL_PIN_LABEL_SIZE];
            if (pin->controller == NULL) snprintf(label, sizeof(label), "GPIO %u", pin->number);
            else snprintf(label, sizeof(label), "%s P%u", pin->controller->name, pin->number);
            bool seen = false;
            for (size_t k = 0; k < count; ++k) {
                if (strcmp(out[k].label, label) == 0) seen = true;
            }
            if (seen) continue;
            const hal_device_t *owner = hal__pin_owner(pin);
            if (owner == NULL && strcmp(preset->type, "i2c") == 0) owner = preset->bus;
            snprintf(out[count].label, sizeof(out[count].label), "%s", label);
            out[count++].owner = owner != NULL ? owner->name : NULL;
        }
    }
    return count;
}

size_t external_modules__gpio_list(bruce_external_gpio_t *out, size_t capacity, bool output) {
    if (out == NULL) return 0;
    size_t count = 0;
    for (int gpio = 0; gpio < GPIO_NUM_MAX && count < capacity; ++gpio) {
        if (!GPIO_IS_VALID_GPIO(gpio) || (output && !GPIO_IS_VALID_OUTPUT_GPIO(gpio))) continue;
        const hal_pin_t pin = HAL_SOC_PIN(gpio);
        const hal_device_t *owner = hal__pin_owner(&pin);
        out[count].gpio = gpio;
        if (owner != NULL) out[count].owner = owner->name;
        else {
            /* SPI/I2C buses hold their pins in the bus config, not as HAL pins. */
            const char *bus = external_modules__spi_pin_owner(gpio);
            if (bus == NULL) bus = external_modules__i2c_pin_owner(gpio);
            out[count].owner = bus != NULL                            ? bus
                               : external_modules__gpio_blocked(gpio) ? "Reserved"
                                                                      : NULL;
        }
        ++count;
    }
    return count;
}

void external_modules__init(void) {
    const hal_wiring_preset_t *i2c = hal__wiring_preset("i2c", 0);
    if (i2c != NULL) {
        external_modules__config_i2c_pins(hal_pin_soc_gpio(hal__wiring_pin(i2c, "sda")),
                                         hal_pin_soc_gpio(hal__wiring_pin(i2c, "scl")));
    }
    external_modules__config_init();
    external_modules__spi_bus_init();
    external_modules__uart_pool_reset();
    external_modules__gps_init();
    external_modules__radio_init();
    external_modules__ports_init();
    external_modules__i2c_bus_init();
    external_modules__i2c_init();
    external_modules__audio_init();
}
