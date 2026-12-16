#include "idasen.h"
#include <string.h>
#include "core_sdk/runtime.h"

#define LINAK(id) "99fa" id "-338a-1024-8a49-009c0215f78a"

bool idasen__detect(idasen_t *desk, int count) {
    *desk = (idasen_t){.control = -1, .position = -1};
    for (int i = 0; i < count; ++i) {
        bluetooth_gatt__item_t item, service;
        if (bluetooth_gatt__item(i, &item) != BRUCE_OK) return false;
        if (item.service == i || item.restricted) continue;
        bool control = !strcmp(item.uuid, LINAK("0002")) && (item.properties & BRUCE_GATT_WRITE_NO_RESPONSE);
        bool position = !strcmp(item.uuid, LINAK("0021")) && (item.properties & BRUCE_GATT_READ);
        if (!control && !position) continue;
        if (bluetooth_gatt__item(item.service, &service) != BRUCE_OK) return false;
        if (strcmp(service.uuid, control ? LINAK("0001") : LINAK("0020"))) continue;
        int *slot = control ? &desk->control : &desk->position;
        if (*slot >= 0) return false;
        *slot = i;
    }
    return desk->control >= 0 && desk->position >= 0;
}

/* Hundredths of a centimetre from the IDASEN minimum of 62 cm. */
static int idasen__decode(const bluetooth_gatt__value_t *value) {
    int raw = value->data[0] | (value->data[1] << 8);
    return value->length == 4 && raw <= 6500 ? 6200 + raw : BRUCE_ERR_IO;
}

int idasen__height(const idasen_t *desk, bluetooth_gatt__value_t *value) {
    int result = bluetooth_gatt__read(desk->position, value);
    return result == BRUCE_OK ? idasen__decode(value) : result;
}

bruce_result_t idasen__move(const idasen_t *desk, const bluetooth_gatt__value_t *value, int direction) {
    const uint8_t stop[] = {0xff, 0};
    if (!direction) return bluetooth_gatt__write(desk->control, stop, sizeof(stop), NULL, 0);
    if ((direction != 1 && direction != -1) || !value || value->index != desk->position ||
        runtime__now() - value->time_ms > 300) return BRUCE_ERR_INVALID_STATE;
    int height = idasen__decode(value);
    if (height < 0 || (direction > 0 ? height >= 12700 : height <= 6200)) return BRUCE_ERR_INVALID_STATE;
    uint8_t command[] = {direction > 0 ? 0x47 : 0x46, 0};
    return bluetooth_gatt__write(desk->control, command, sizeof(command), stop, 350);
}
