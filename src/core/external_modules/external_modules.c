#include "external_modules.h"

#include <stdio.h>
#include <string.h>

#include "hal/hal.h"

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
            snprintf(out[count].label, sizeof(out[count].label), "%s", label);
            out[count++].owner = owner != NULL ? owner->name : NULL;
        }
    }
    return count;
}

void external_modules__init(void) {
    external_modules__config_init();
    external_modules__gps_init();
    external_modules__radio_init();
    external_modules__ports_init();
}
