#pragma once

/* The "wifi scan" front ends, dispatched to by wifi_app.c (and reused by
 * "wifi on" when no saved network is in range). Both build straight on
 * core_sdk/wifi.h's scan API. */

/* Non-interactive list of nearby networks, one row each, for a terminal or a
 * pipeline. Returns 0 on success, -1 on scan failure. */
int wifi_scan__list(void);

/* Interactive picker: scan, list every visible network with its
 * saved/open/locked state, connect (prompting for a password when needed and
 * saving it on success) on selection, and rescan. Returns 0 when the user
 * leaves, -1 on a scan error. */
int wifi_scan__gui(void);
