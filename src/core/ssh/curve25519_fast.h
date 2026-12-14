#pragma once

#include "core/lib/lib.h"

/* Speeds up wolfSSL's Curve25519 and Ed25519 for the calling task until
 * curve25519_fast__end(), if the curve25519 library is in /lib and can be
 * loaded; without it the firmware's small version does the same work slowly.
 * NULL when nothing was loaded, also inside another begin/end. */
lib_handle_t *curve25519_fast__begin(void);
void curve25519_fast__end(lib_handle_t *lib);
