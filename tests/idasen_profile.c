/* Host test. Link with src/modules/bluetooth/idasen.c and -Isrc. */
#include <assert.h>
#include "modules/bluetooth/idasen.h"
#include "core_sdk/runtime.h"

static bluetooth_gatt__item_t items[] = {
    {.uuid = "99fa0001-338a-1024-8a49-009c0215f78a"},
    {.uuid = "99fa0020-338a-1024-8a49-009c0215f78a", .service = 1},
    {.uuid = "99fa0002-338a-1024-8a49-009c0215f78a", .properties = BRUCE_GATT_WRITE_NO_RESPONSE},
    {.uuid = "99fa0021-338a-1024-8a49-009c0215f78a", .service = 1, .properties = BRUCE_GATT_READ},
};
static int writes, command;

uint64_t runtime__now(void) { return 1000; }

bruce_result_t bluetooth_gatt__item(int i, bluetooth_gatt__item_t *out) {
    assert(i >= 0 && i < 4);
    *out = items[i];
    return BRUCE_OK;
}

bruce_result_t bluetooth_gatt__read(int index, bluetooth_gatt__value_t *out) {
    assert(index == 3);
    *out = (bluetooth_gatt__value_t){.index = 3, .time_ms = 950, .length = 4, .data = {0x20, 3}};
    return BRUCE_OK;
}

bruce_result_t bluetooth_gatt__write(int index, const uint8_t *data, size_t length,
                                     const uint8_t *after, uint32_t delay_ms) {
    assert(index == 2 && length == 2 && !data[1]);
    if (data[0] == 0xff) assert(!after && !delay_ms);
    else assert(after && after[0] == 0xff && !after[1] && delay_ms == 350);
    command = data[0];
    ++writes;
    return BRUCE_OK;
}

int main(void) {
    idasen_t desk;
    bluetooth_gatt__value_t value;
    assert(!idasen__detect(&desk, 3));
    items[2].service = 1;
    assert(!idasen__detect(&desk, 4));
    items[2].service = 0;
    assert(idasen__detect(&desk, 4));
    assert(idasen__height(&desk, &value) == 7000);
    assert(!idasen__move(&desk, &value, 1) && command == 0x47);
    assert(!idasen__move(&desk, &value, -1) && command == 0x46);
    assert(!idasen__move(&desk, NULL, 0) && command == 0xff);
    value.data[0] = value.data[1] = 0;
    assert(idasen__move(&desk, &value, -1) == BRUCE_ERR_INVALID_STATE);
    value.data[0] = 0x64;
    value.data[1] = 0x19;
    assert(idasen__move(&desk, &value, 1) == BRUCE_ERR_INVALID_STATE);
    value.time_ms = 600;
    assert(idasen__move(&desk, &value, -1) == BRUCE_ERR_INVALID_STATE);
    value.time_ms = 950;
    value.length = 2;
    assert(idasen__move(&desk, &value, -1) == BRUCE_ERR_INVALID_STATE);
    assert(writes == 3);
}
