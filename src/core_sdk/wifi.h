#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

/**
 * @brief Wi-Fi connections, scanning, and status.
 */

#define BRUCE_WIFI_SSID_MAX_LEN 32

typedef struct {
    char ssid[BRUCE_WIFI_SSID_MAX_LEN + 1];
    int8_t rssi;
    uint8_t channel;
    uint8_t authmode;
} wifi__network_t;

/**
 * @brief Stops the station, access point, and Wi-Fi radio.
 */
bruce_result_t wifi__disconnect(void);

/** @brief Stops the station and keeps the configured access point running, if active. */
bruce_result_t wifi__disconnect_station(void);

/** @brief Stops the access point and keeps the station running, if active. */
bruce_result_t wifi__stop_ap(void);

/**
 * @brief Connects to a Wi-Fi network by SSID/password while preserving any running AP.
 *
 * @param ssid Network SSID to connect to.
 * @param password Network password, or "" for an open network.
 * @param timeout_ms Connection timeout in milliseconds.
 */
bruce_result_t wifi__connect(const char *ssid, const char *password, uint32_t timeout_ms);

/** @brief Connects using a previously saved Wi-Fi credential (see config.h). */
bruce_result_t wifi__connect_known(void);

/**
 * @brief Starts wifi__connect_known() on a Core task and returns at once.
 *
 * The scan and connect attempts can take many seconds; this keeps the caller
 * responsive. Joins a background connect that is already running, and
 * returns BRUCE_OK straight away when Wi-Fi is already connected. Follow up
 * with wifi__connect_known_poll().
 */
bruce_result_t wifi__connect_known_start(void);

/**
 * @brief Result of the background connect.
 *
 * BRUCE_ERR_BUSY while it runs, BRUCE_OK once Wi-Fi is connected, otherwise
 * what the last wifi__connect_known_start() ended with (BRUCE_ERR_NOT_FOUND
 * when no saved network is in range, BRUCE_ERR_INVALID_STATE if none ran).
 */
bruce_result_t wifi__connect_known_poll(void);

/** @brief Starts the configured access point while preserving the station connection. */
bruce_result_t wifi__setup_ap(void);

/**
 * @brief Scans for nearby Wi-Fi networks.
 *
 * Returns the number of networks copied into `networks` (0 on an empty
 * scan) or a negative BRUCE_ERR_* value on failure. Blocks the calling
 * process until the scan completes or times out; a caller that wants to
 * animate progress or offer cancellation should use wifi__scan_start() /
 * wifi__scan_poll() / wifi__scan_cancel() instead.
 *
 * @param networks Array to receive scanned networks.
 * @param capacity Number of entries networks can hold.
 */
int wifi__scan(wifi__network_t *networks, size_t capacity);

/**
 * @brief Starts a Wi-Fi scan without waiting for it to finish.
 *
 * Only one scan runs on the radio at a time; calling this while another
 * caller's scan is in flight (or uncollected) joins that round instead of
 * restarting it, so concurrent scanners share one result set rather than
 * stepping on each other. Must be matched by one wifi__scan_poll() call
 * that doesn't return BRUCE_ERR_TIMEOUT, or one wifi__scan_cancel().
 */
bruce_result_t wifi__scan_start(void);

/**
 * @brief Waits up to `timeout_ms` for a scan started with wifi__scan_start()
 * to finish, returning its results if it has.
 *
 * Returns the number of networks copied into `networks` (0 on an empty
 * scan), BRUCE_ERR_TIMEOUT if the scan is still running when `timeout_ms`
 * elapses (the scan itself is unaffected -- call again to keep waiting, or
 * wifi__scan_cancel() to give up on it), or another negative BRUCE_ERR_*
 * value on failure. Calling this without a scan in flight (no prior
 * wifi__scan_start(), or one already collected) just waits out the timeout
 * and returns BRUCE_ERR_TIMEOUT.
 *
 * A caller that joined the same round as another process still gets its
 * own copy, capped to its own `capacity`.
 *
 * @param networks Array to receive scanned networks.
 * @param capacity Number of entries networks can hold.
 * @param timeout_ms How long to wait for this poll before giving up.
 */
int wifi__scan_poll(wifi__network_t *networks, size_t capacity, uint32_t timeout_ms);

/**
 * @brief Aborts a scan started with wifi__scan_start(), if one is running.
 *
 * Best-effort and safe to call with no scan in flight.
 */
bruce_result_t wifi__scan_cancel(void);

/**
 * @brief Transmits one raw 802.11 frame, bringing the radio up if needed.
 *
 * Ensures the Wi-Fi radio is running (keeping an existing access-point mode,
 * otherwise starting as a station), optionally parks it on `channel`, and
 * sends `frame` verbatim as a single 802.11 packet. The caller builds the
 * whole frame, including its header; the driver fills only the sequence
 * number. Intended for tools that craft their own management frames (e.g. a
 * beacon broadcast) and drive the timing themselves from the calling app's
 * own task -- Core keeps no task or state for them.
 *
 * Setting a channel moves the whole radio, so an active station connection
 * or access point may be disrupted.
 *
 * @param frame Complete 802.11 frame to transmit.
 * @param length Frame length in bytes (1..1500).
 * @param channel 2.4/5 GHz channel to transmit on, or 0 to leave the radio
 *                on its current channel.
 * @permission wifi
 */
bruce_result_t wifi__tx_raw(const void *frame, size_t length, uint8_t channel);

/**
 * @brief Keeps the Wi-Fi radio awake (no modem sleep) while held.
 *
 * By default the radio sleeps between the access point's beacons, which
 * delays each packet by up to a beacon interval (~100 ms). For an app that
 * exchanges data continuously (screen sharing, streaming), at the cost of
 * power. Counted: each true needs a false; not released when a process ends.
 * Bluetooth sharing the radio may refuse it (then logged, still BRUCE_OK).
 *
 * @param awake true to take a hold, false to give one back.
 * @permission wifi
 */
bruce_result_t wifi__hold_awake(bool awake);

/** @brief Whether Wi-Fi is currently connected to a network. Returns false when unavailable or denied. */
bool wifi__is_connected(void);

/** @brief Whether the Wi-Fi access point is currently running. Returns false when unavailable or denied. */
bool wifi__is_ap_running(void);

/**
 * @brief Station SSID when connected, otherwise the running access point SSID.
 *
 * Returns a pointer into Core-owned storage, or NULL when not currently
 * available; callers must not free it and should copy it before making
 * another wifi__* call.
 */
const char *wifi__get_ssid(void);

/**
 * @brief Station IPv4 address when connected, otherwise the running access point address.
 *
 * Returns a pointer into Core-owned storage, or NULL when not currently
 * available; callers must not free it and should copy it before making
 * another wifi__* call.
 */
const char *wifi__get_ip(void);

/** @brief Running access point SSID, or NULL. Same storage rules as wifi__get_ssid(). */
const char *wifi__get_ap_ssid(void);

/** @brief Running access point IPv4 address, or NULL. Same storage rules as wifi__get_ip(). */
const char *wifi__get_ap_ip(void);

/**
 * @brief Wi-Fi station MAC address.
 *
 * Returns a pointer into Core-owned storage, or NULL when not currently
 * available; callers must not free it and should copy it before making
 * another wifi__* call.
 */
const char *wifi__get_mac(void);
