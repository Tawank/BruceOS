/* Backend-agnostic facade: dispatches to whichever BLE host stack is
 * compiled in (bluetooth_bluedroid.c or bluetooth_nimble.c -- selected in
 * src/CMakeLists.txt by CONFIG_BT_NIMBLE_ENABLED). Both backends implement
 * bluetooth__stack_init(), declared in bluetooth_internal.h. */

#include "core/bluetooth/bluetooth.h"

#include "core/bluetooth/bluetooth_internal.h"

#include "core_sdk/bluetooth.h"
#include <ctype.h>
#include <string.h>

bruce_result_t bluetooth__init(void) { return bluetooth__stack_init(); }

bruce_result_t bluetooth__parse_address(const char *text, uint8_t address[BRUCE_BLUETOOTH_ADDRESS_LEN]) {
    if (!text || !address || strlen(text) != 17) return BRUCE_ERR_INVALID_ARGUMENT;
    for (size_t i = 0; i < BRUCE_BLUETOOTH_ADDRESS_LEN; i++) {
        if (i && text[i * 3 - 1] != ':') return BRUCE_ERR_INVALID_ARGUMENT;
        unsigned byte = 0;
        for (size_t j = 0; j < 2; j++) {
            int c = (unsigned char)text[i * 3 + j];
            if (!isxdigit(c)) return BRUCE_ERR_INVALID_ARGUMENT;
            byte = byte * 16 + (isdigit(c) ? c - '0' : toupper(c) - 'A' + 10);
        }
        address[i] = (uint8_t)byte;
    }
    return BRUCE_OK;
}
