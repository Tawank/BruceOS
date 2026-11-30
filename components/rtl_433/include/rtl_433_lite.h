#pragma once

#include "data.h"
#include "pulse_data.h"

/* Gets each message a decoder made; `data` is the caller's to free. */
typedef void (*rtl_433_lite_output_fn)(void *context, char const *model, data_t *data);

/* Runs the OOK decoders on `pulses`, in rtl_433's priority order, stopping
 * at the first priority that produced a message. Returns the number of
 * messages. */
int rtl_433_lite_decode(pulse_data_t const *pulses, rtl_433_lite_output_fn output, void *context);
