#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

/**
 * @brief BLE advertisement scanning and central connections.
 */

#define BRUCE_BLUETOOTH_NAME_MAX 63
#define BRUCE_BLUETOOTH_ADDRESS_LEN 6
/* Most bytes of advertising payload bluetooth__advertise_raw() accepts -- one
 * legacy advertising PDU. */
#define BRUCE_BLUETOOTH_ADV_DATA_MAX 31

typedef struct {
    uint8_t address[BRUCE_BLUETOOTH_ADDRESS_LEN];
    uint8_t address_type;
    int8_t rssi;
    char name[BRUCE_BLUETOOTH_NAME_MAX + 1];
} bluetooth__device_t;

/**
 * @brief Performs a synchronous BLE advertisement scan.
 *
 * Returns the number of unique devices copied to `devices`, or a negative
 * BRUCE_ERR_* value. A zero timeout selects the Core default. Results are
 * ordered by descending RSSI. Blocks the calling process for the scan's
 * duration; a caller that wants to animate progress or offer cancellation
 * should use bluetooth__scan_start() / bluetooth__scan_poll() /
 * bluetooth__scan_cancel() instead.
 *
 * @param devices Array to receive scanned devices.
 * @param capacity Number of entries devices can hold.
 * @param timeout_ms Scan duration in milliseconds, or 0 for the Core default.
 */
int bluetooth__scan_ble(bluetooth__device_t *devices, size_t capacity, uint32_t timeout_ms);

/**
 * @brief Starts a BLE advertisement scan without waiting for it to finish.
 *
 * Only one scan runs on the radio at a time; calling this while another
 * caller's scan is in flight (or uncollected) joins that round instead of
 * restarting it, so concurrent scanners share one result set rather than
 * stepping on each other -- the joining caller's own `timeout_ms` is then
 * ignored, since the round is already running to the first caller's. Must
 * be matched by one bluetooth__scan_poll() call that doesn't return
 * BRUCE_ERR_TIMEOUT, or one bluetooth__scan_cancel().
 *
 * @param timeout_ms Scan duration in milliseconds, or 0 for the Core default.
 */
bruce_result_t bluetooth__scan_start(uint32_t timeout_ms);

/**
 * @brief Waits up to `timeout_ms` for a scan started with
 * bluetooth__scan_start() to finish, returning its results if it has.
 *
 * Returns the number of devices copied into `devices` (0 on an empty scan),
 * BRUCE_ERR_TIMEOUT if the scan is still running when `timeout_ms` elapses
 * (the scan itself is unaffected -- call again to keep waiting, or
 * bluetooth__scan_cancel() to give up on it), or another negative
 * BRUCE_ERR_* value on failure. Calling this without a scan in flight (no
 * prior bluetooth__scan_start(), or one already collected) just waits out
 * the timeout and returns BRUCE_ERR_TIMEOUT. Results are ordered by
 * descending RSSI.
 *
 * A caller that joined the same round as another process still gets its
 * own copy, capped to its own `capacity`.
 *
 * @param devices Array to receive scanned devices.
 * @param capacity Number of entries devices can hold.
 * @param timeout_ms How long to wait for this poll before giving up.
 */
int bluetooth__scan_poll(bluetooth__device_t *devices, size_t capacity, uint32_t timeout_ms);

/**
 * @brief Aborts a scan started with bluetooth__scan_start(), if one is running.
 *
 * Best-effort and safe to call with no scan in flight.
 */
bruce_result_t bluetooth__scan_cancel(void);

/**
 * @brief Broadcasts one raw BLE advertisement from a given random address.
 *
 * Brings the Bluetooth stack up if needed, (re)configures non-connectable
 * advertising to use `address` as a static random address with `adv_data` as
 * the raw advertising payload, and starts advertising. The controller keeps
 * broadcasting it until the next bluetooth__advertise_raw() or a
 * bluetooth__advertise_stop(). Intended for a tool that cycles through many
 * fake identities from its own task (e.g. an advertisement broadcast) -- Core
 * keeps no advertising task or identity list for it.
 *
 * For authorized security testing only.
 *
 * @param address Six address bytes in display (MAC) order; the backend sets
 *                the static-random top bits itself.
 * @param adv_data Raw advertising payload (AD structures), or NULL when empty.
 * @param adv_len Payload length, at most BRUCE_BLUETOOTH_ADV_DATA_MAX bytes.
 * @param connectable Advertise connectable (ADV_IND) rather than
 *                    non-connectable (ADV_NONCONN_IND). Device-pairing
 *                    pop-ups (Fast Pair, SwiftPair, ...) only react to
 *                    connectable advertisements; any connection a central
 *                    opens is dropped immediately, since no service backs it.
 * @permission bt
 */
bruce_result_t bluetooth__advertise_raw(
    const uint8_t address[BRUCE_BLUETOOTH_ADDRESS_LEN], const void *adv_data, size_t adv_len, bool connectable
);

/**
 * @brief Stops advertising started by bluetooth__advertise_raw().
 *
 * Safe (BRUCE_OK) when no advertising is running.
 *
 * @permission bt
 */
bruce_result_t bluetooth__advertise_stop(void);

/** Advertising transmit-power levels, mapped per chip to the strongest it has. */
typedef enum {
    BRUCE_BLUETOOTH_TX_POWER_LOW,
    BRUCE_BLUETOOTH_TX_POWER_MEDIUM,
    BRUCE_BLUETOOTH_TX_POWER_HIGH,
    BRUCE_BLUETOOTH_TX_POWER_MAX,
} bruce_bluetooth_tx_power_t;

/**
 * @brief Sets the transmit power used for advertising.
 *
 * Takes effect on the next advertisement. Requires the Bluetooth controller to
 * be up (e.g. after a bluetooth__advertise_raw()); otherwise returns an error.
 *
 * @param level One of the bruce_bluetooth_tx_power_t levels.
 * @permission bt
 */
bruce_result_t bluetooth__set_adv_tx_power(bruce_bluetooth_tx_power_t level);

typedef enum {
    BLUETOOTH_LINK_CONNECT,  /**< Discover HID and enable compatible keyboard and gamepad input when permitted. */
    BLUETOOTH_LINK_PAIR,     /**< Request encryption and bonding. */
    BLUETOOTH_LINK_KEYBOARD, /**< Pair and accept Bruce Keyboard input. Requires input permission. */
} bluetooth__link_mode_t;

typedef enum {
    BLUETOOTH_LINK_IDLE,
    BLUETOOTH_LINK_CONNECTING,
    BLUETOOTH_LINK_PAIRING,
    BLUETOOTH_LINK_DISCOVERING,
    BLUETOOTH_LINK_READY,
    BLUETOOTH_LINK_CLOSING,
} bluetooth__link_state_t;

typedef struct {
    bluetooth__device_t device;
    bluetooth__link_mode_t mode; /**< Updated to KEYBOARD after automatic subscription. */
    bluetooth__link_state_t state;
    bruce_result_t result; /**< Last setup error when idle. */
    bool gamepad; /**< A gamepad input report is subscribed, possibly alongside a keyboard. */
    bool bonded; /**< True for a ready peer with saved pairing keys. */
} bluetooth__link_t;

/** Start the single system BLE link using a scan result, including address type.
 * Requires bt. Returns BUSY if occupied or UNSUPPORTED without NimBLE central.
 * Poll bluetooth__link_status() for completion. Leaving the app keeps the link.
 * @param device Selected BLE scan result or saved identity.
 * @param mode Use BLUETOOTH_LINK_CONNECT for automatic keyboard and gamepad setup with input permission.
 * @permission bt
 */
bruce_result_t bluetooth__connect(const bluetooth__device_t *device, bluetooth__link_mode_t mode);
/** Copy current link state without starting the Bluetooth stack. Requires bt. */
bruce_result_t bluetooth__link_status(bluetooth__link_t *out);
/** Cancel setup or close the system link asynchronously. Retains bonds. Requires bt. */
bruce_result_t bluetooth__disconnect(void);

/** Parse six colon-separated hexadecimal address bytes in display order. */
bruce_result_t bluetooth__parse_address(const char *text, uint8_t address[BRUCE_BLUETOOTH_ADDRESS_LEN]);

/**
 * @brief Remove one BLE bond and disconnect that peer if connected.
 * @param device Selected device, including address type.
 * @permission bt
 */
bruce_result_t bluetooth__forget(const bluetooth__device_t *device);

/**
 * @brief List saved BLE peer identities, including offline peers.
 * @param devices Buffer for addresses and address types. Names and RSSI are unavailable.
 * @param capacity Maximum entries to copy.
 * @return Number copied or a negative Core error.
 * @permission bt
 */
int bluetooth__bonded_devices(bluetooth__device_t *devices, size_t capacity);
