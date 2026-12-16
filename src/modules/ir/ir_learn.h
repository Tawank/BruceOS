#pragma once

#include "core_sdk/result.h"

/* Learn remote: the receiver listens while it's open and lists each button
 * pressed on a remote, to test, rename and pick; Save hands the picked ones
 * to the remote app, as the RF scanner does. `pick_template` first asks for
 * a device's button names to name them by, as they're pressed. */
bruce_result_t ir_learn__run(bool pick_template);
