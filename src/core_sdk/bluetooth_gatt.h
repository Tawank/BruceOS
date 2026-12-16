#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "core_sdk/result.h"

/** @brief Browse primary services on Bruce's current BLE connection. */

#define BRUCE_GATT_MAX_ITEMS 96
#define BRUCE_GATT_MAX_VALUE 512
#define BRUCE_GATT_MAX_WATCHES 6

enum {
    BRUCE_GATT_READ = 0x02,
    BRUCE_GATT_WRITE_NO_RESPONSE = 0x04,
    BRUCE_GATT_WRITE = 0x08,
    BRUCE_GATT_NOTIFY = 0x10,
    BRUCE_GATT_INDICATE = 0x20,
};

typedef struct {
    char uuid[37];
    uint16_t handle;
    uint8_t properties;
    uint8_t service; /**< Index of owning service, or this item's own index for a service. */
    bool restricted; /**< HID input values are reserved for Core. */
} bluetooth_gatt__item_t;

typedef struct {
    uint64_t time_ms;
    uint16_t length;
    uint8_t index;
    uint8_t data[BRUCE_GATT_MAX_VALUE];
} bluetooth_gatt__value_t;

/**
 * @brief Discover services and characteristics. Returns item count or a negative Core error.
 * One process owns the session until close, process exit or disconnection.
 * @permission bt
 */
int bluetooth_gatt__open(void);

/**
 * @brief Get one discovered service or characteristic.
 * @param index Zero-based session index.
 * @param out Item to fill.
 * @permission bt
 */
bruce_result_t bluetooth_gatt__item(int index, bluetooth_gatt__item_t *out);

/**
 * @brief Read the current value of a readable characteristic.
 * @param index Zero-based characteristic index.
 * @param out Value to fill.
 * @permission bt
 */
bruce_result_t bluetooth_gatt__read(int index, bluetooth_gatt__value_t *out);

/**
 * @brief Subscribe to notifications or indications, or restore the previous subscription.
 * @param index Zero-based characteristic index.
 * @param enable True to start watching.
 * @permission bt
 */
bruce_result_t bluetooth_gatt__watch(int index, bool enable);

/**
 * @brief Take the next update without blocking. Returns BRUCE_ERR_TIMEOUT if empty.
 * @param out Value to fill.
 * @permission bt
 */
bruce_result_t bluetooth_gatt__take(bluetooth_gatt__value_t *out);

/** @brief End this process's session and restore its subscriptions without disconnecting. */
void bluetooth_gatt__close(void);
