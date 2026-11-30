#pragma once

#include <stddef.h>

#include "core_sdk/result.h"
#include "core_sdk/rf.h"

/* `burst` as a Bruce .sub file: its key when RCSwitch decoded it, else its
 * raw pulses. 0 when it doesn't fit `size`. */
size_t rf_sub__format(const bruce_rf_burst_t *burst, char *out, size_t size);

/* Writes `burst` to a new file in /BruceRF, named after its protocol;
 * `out_path` gets where. */
bruce_result_t rf_sub__save(const bruce_rf_burst_t *burst, char *out_path, size_t path_size);
