#pragma once

#include "core_sdk/rf.h"
#include "pulse_data.h"

/* Decodes `burst`'s pulses into its `code`, setting `decoded`. `scratch`
 * holds rtl_433's copy of the pulses. */
void rf_decode__burst(bruce_rf_burst_t *burst, pulse_data_t *scratch);
