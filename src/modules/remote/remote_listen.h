#pragma once

#include <stddef.h>

#include "core_sdk/result.h"
#include "remote_file.h"

/* `remote listen <file>`: no screen. Listens for the remote whose buttons
 * `path` holds and presses the device's keys for the ones named as keys
 * (UP, DOWN, LEFT, RIGHT, OK, BACK, EXIT, ...), until stopped. For the
 * background: BG=1 remote listen /BruceIR/tv.ir */
bruce_result_t remote_listen__run(const char *path);

/* How many of `remote`'s buttons are named as a key. */
size_t remote_listen__key_buttons(const remote_t *remote);
