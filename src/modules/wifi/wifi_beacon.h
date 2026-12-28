#pragma once

#include "args.h"

/* The "wifi beacon" command, dispatched to by wifi_app.c: broadcasts fake
 * 802.11 beacon frames for the SSIDs in `parser` (a built-in set if none)
 * until the user stops it. Builds the frames itself and drives the timing
 * from this app's own task, over core_sdk/wifi.h's wifi__tx_raw() -- Core
 * keeps no beacon task or state.
 *
 * For authorized security testing only. Returns 0 when the user stops it, -1
 * if the broadcast could not start. */
int wifi_beacon__run(ArgParser *parser);
