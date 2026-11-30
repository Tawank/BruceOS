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
} rf_decode_code_t;

/* Decodes on/off times in us (on positive, off negative) with RCSwitch's
 * protocols; false when no frame matches one. `slack_us` widens RCSwitch's
 * tolerance by how far the times may be off (a sampled capture's step). */
bool rf_decode__rcswitch(const int32_t *pulses, size_t count, uint32_t slack_us, rf_decode_code_t *out_code);

/* The protocol's name in a .sub file, as Bruce names them. */
void rf_decode__name(int protocol, char *out, size_t size);

/* `value` as hex, without leading zeros. */
void rf_decode__hex(uint64_t value, char *out, size_t size);

/* A .sub file: the decoded code when `code` isn't NULL, else the raw pulses. */
size_t rf_decode__sub(uint32_t frequency_khz, const rf_decode_code_t *code, const int32_t *pulses, size_t count,
                      char *out, size_t size);
