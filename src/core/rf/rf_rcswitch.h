#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A remote's code, as RCSwitch decodes it. */
typedef struct {
    int protocol;      /* RCSwitch's protocol number, 1 to 12. */
    uint32_t pulse_us; /* Its timing unit (a .sub file's TE). */
    uint8_t bits;
    uint64_t value;
} rf_rcswitch_code_t;

/* Decodes on/off times in us (on positive, off negative) with RCSwitch's
 * protocols; false when no frame matches one. `slack_us` widens RCSwitch's
 * tolerance by how far the times may be off (a sampled capture's step). */
bool rf_rcswitch__decode(const int32_t *pulses, size_t count, uint32_t slack_us, rf_rcswitch_code_t *out_code);

/* One frame of `code` as RCSwitch sends it (send()): the bits from the top,
 * then the sync, as on/off times in us. 0 when the protocol is unknown or
 * it doesn't fit `max`. A `pulse_us` of 0 is the protocol's own. */
size_t rf_rcswitch__encode(const rf_rcswitch_code_t *code, int32_t *out, size_t max);
