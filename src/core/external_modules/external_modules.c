#include "external_modules.h"

#include <stdio.h>
#include <string.h>

#include "hal/hal_gpio.h"
#include "esp_private/esp_gpio_reserve.h"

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

void external_modules__init(void) {
    const hal_wiring_preset_t *i2c = hal__wiring_preset("i2c", 0);
    if (i2c != NULL) {
        external_modules__config_i2c_pins(hal_pin_soc_gpio(hal__wiring_pin(i2c, "sda")),
                                         hal_pin_soc_gpio(hal__wiring_pin(i2c, "scl")));
    }
    external_modules__config_init();
    external_modules__gps_init();
    external_modules__radio_init();
    external_modules__ports_init();
    external_modules__i2c_init();
}
