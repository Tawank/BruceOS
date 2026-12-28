#pragma once

#include <stdint.h>

#include "core_sdk/result.h"

/* Helpers shared by the "wifi" front ends -- the connection commands in
 * wifi_app.c, the scan list/picker in wifi_scan.c, and the beacon broadcast
 * in wifi_beacon.c -- so they post notifications and phrase failures the same
 * way. None of them holds any Wi-Fi logic; that all lives behind
 * core_sdk/wifi.h. */

/* Mirrors wifi__connect()'s own default (core/wifi/wifi_common.c) -- there's
 * no accessor for it, so this is just the upper bound callers use to size a
 * "Connecting..." banner's lifetime, not a behavioral dependency. */
#define WIFI_APP_CONNECT_TIMEOUT_MS 10000u

/* Why a wifi__* call failed, phrased for whoever is holding the device
 * rather than as a bare error number. Never NULL. */
const char *wifi_app__result_label(bruce_result_t result);

/* Posts a Wi-Fi notification: `title` in bold, `text` (or NULL) under it.
 * How (or whether) it reaches the user -- a GUI banner or a console line --
 * is decided by the notification service, not here. */
void wifi_app__notify(const char *icon, const char *title, const char *text, uint32_t duration_ms);
