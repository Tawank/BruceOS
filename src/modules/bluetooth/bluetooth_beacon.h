#pragma once

#include "args.h"

/* The "bluetooth beacon" command, dispatched to by bluetooth_app.c: floods
 * fake BLE pairing pop-ups until the user stops it. The first positional is
 * the spam type -- all (default), windows (SwiftPair), android (Fast Pair),
 * samsung, ibeacon, or custom (the remaining positionals are the advertised
 * names) -- and in GUI mode with no arguments a picker chooses it. Each round
 * advertises one device from a fresh random address, over
 * core_sdk/bluetooth.h's bluetooth__advertise_raw(); it builds the payloads
 * and drives the timing from this app's own task, so Core keeps no
 * advertising task or state. In GUI mode "Minimise" backgrounds the app and
 * keeps it advertising.
 *
 * For authorized security testing only. Returns 0 when the user stops it, -1
 * if advertising could not start. */
int bluetooth_beacon__run(ArgParser *parser);
