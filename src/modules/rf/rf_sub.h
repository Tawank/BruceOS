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

/* Writes `count` bursts to one new file in /BruceRF, each as rf_sub__format()
 * puts it: the remote app reads them as a remote's buttons. */
bruce_result_t rf_sub__save_many(const bruce_rf_burst_t *const *bursts, size_t count, char *out_path, size_t path_size);
