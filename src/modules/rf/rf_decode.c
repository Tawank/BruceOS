#include "rf_decode.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* RCSwitch's protocol table and receiver (rc-switch, RCSwitch.cpp): pulse
 * length, then sync, zero and one as {high, low} in pulses. */
typedef struct {
    uint16_t pulse_us;
    uint8_t sync[2];
    uint8_t zero[2];
    uint8_t one[2];
    bool inverted;
} rf_decode_protocol_t;

static const rf_decode_protocol_t RF_DECODE_PROTOCOLS[] = {
    {350, {1, 31},  {1, 3},  {3, 1},  false},
    {650, {1, 10},  {1, 2},  {2, 1},  false},
    {100, {30, 71}, {4, 11}, {9, 6},  false},
    {380, {1, 6},   {1, 3},  {3, 1},  false},
    {500, {6, 14},  {1, 2},  {2, 1},  false},
    {450, {23, 1},  {1, 2},  {2, 1},  true }, /* HT6P20B */
    {150, {2, 62},  {1, 6},  {6, 1},  false}, /* HS2303-PT */
    {200, {3, 130}, {7, 16}, {3, 16}, false}, /* Conrad RS-200 RX */
    {200, {130, 7}, {16, 7}, {16, 3}, true }, /* Conrad RS-200 TX */
    {365, {18, 1},  {3, 1},  {1, 3},  true }, /* 1ByOne doorbell */
    {270, {36, 1},  {1, 2},  {2, 1},  true }, /* HT12E */
    {320, {36, 1},  {1, 2},  {2, 1},  true }, /* SM5212 */
};
#define RF_DECODE_PROTOCOL_COUNT (sizeof(RF_DECODE_PROTOCOLS) / sizeof(RF_DECODE_PROTOCOLS[0]))
#define RF_DECODE_SEPARATION_US 4300 /* nSeparationLimit */
#define RF_DECODE_TOLERANCE 60       /* nReceiveTolerance, % of the pulse length. */
#define RF_DECODE_RAW_PER_LINE 512   /* Bruce's RAW_Data values per line. */

static bool rf_decode__near(uint32_t duration, uint32_t expected, uint32_t tolerance) {
    return (duration > expected ? duration - expected : expected - duration) < tolerance;
}

/* A duration, whether on or off. */
static uint32_t rf_decode__at(const int32_t *pulses, size_t i) { return (uint32_t)abs(pulses[i]); }

/* receiveProtocol(): `timings[0]` is the gap that starts the frame, then
 * the data's pairs, then the next frame's sync before its gap. */
static bool rf_decode__frame(const rf_decode_protocol_t *protocol, const int32_t *timings, size_t count,
                             rf_decode_code_t *out) {
    if (count <= 7) return false;
    uint32_t sync = protocol->sync[0] > protocol->sync[1] ? protocol->sync[0] : protocol->sync[1];
    uint32_t delay = rf_decode__at(timings, 0) / sync;
    uint32_t tolerance = delay * RF_DECODE_TOLERANCE / 100;
    uint64_t value = 0;
    for (size_t i = protocol->inverted ? 2 : 1; i < count - 1; i += 2) {
        value <<= 1;
        if (rf_decode__near(rf_decode__at(timings, i), delay * protocol->zero[0], tolerance) &&
            rf_decode__near(rf_decode__at(timings, i + 1), delay * protocol->zero[1], tolerance)) {
            continue;
        }
        if (rf_decode__near(rf_decode__at(timings, i), delay * protocol->one[0], tolerance) &&
            rf_decode__near(rf_decode__at(timings, i + 1), delay * protocol->one[1], tolerance)) {
            value |= 1;
            continue;
        }
        return false;
    }
    size_t bits = (count - 1) / 2;
    if (bits > 64) return false;
    *out = (rf_decode_code_t){.pulse_us = delay, .bits = (uint8_t)bits, .value = value};
    return true;
}

bool rf_decode__rcswitch(const int32_t *pulses, size_t count, rf_decode_code_t *out_code) {
    /* Each frame runs from one gap to the next; one cut off by the capture's end isn't tried. */
    for (size_t start = 0; start < count; ++start) {
        if (rf_decode__at(pulses, start) <= RF_DECODE_SEPARATION_US) continue;
        size_t end = start + 1;
        while (end < count && rf_decode__at(pulses, end) <= RF_DECODE_SEPARATION_US) end++;
        if (end >= count) break;
        for (size_t p = 0; p < RF_DECODE_PROTOCOL_COUNT; ++p) {
            if (rf_decode__frame(&RF_DECODE_PROTOCOLS[p], pulses + start, end - start, out_code)) {
                out_code->protocol = (int)p + 1;
                return true;
            }
        }
        start = end - 1;
    }
    return false;
}

/* Bruce's names for RCSwitch's protocols (rf_legacy_migrate.cpp). */
void rf_decode__name(int protocol, char *out, size_t size) {
    if (protocol == 1) snprintf(out, size, "Princeton");
    else if (protocol == 6) snprintf(out, size, "Holtek_HT12");
    else snprintf(out, size, "RcSwitch_%d", protocol);
}

void rf_decode__hex(uint64_t value, char *out, size_t size) {
    uint32_t high = (uint32_t)(value >> 32), low = (uint32_t)value;
    if (high != 0) snprintf(out, size, "%lX%08lX", (unsigned long)high, (unsigned long)low);
    else snprintf(out, size, "%lX", (unsigned long)low);
}

/* Appends to `out`; false once it doesn't fit. */
static bool rf_decode__add(char *out, size_t size, size_t *used, const char *format, ...) {
    va_list args;
    va_start(args, format);
    int n = vsnprintf(out + *used, size - *used, format, args);
    va_end(args);
    if (n < 0 || (size_t)n >= size - *used) return false;
    *used += (size_t)n;
    return true;
}

size_t rf_decode__sub(uint32_t frequency_khz, const rf_decode_code_t *code, const int32_t *pulses, size_t count,
                      char *out, size_t size) {
    size_t used = 0;
    bool ok = rf_decode__add(out, size, &used, "Filetype: Bruce SubGhz File\nVersion: 1\nFrequency: %lu\n",
                             (unsigned long)frequency_khz * 1000ul) &&
              rf_decode__add(out, size, &used, "Preset: FuriHalSubGhzPresetOok270Async\n");
    if (code != NULL) {
        char name[16];
        rf_decode__name(code->protocol, name, sizeof(name));
        ok = ok && rf_decode__add(out, size, &used, "Protocol: %s\nBit: %u\nKey:", name, code->bits);
        for (int shift = 56; ok && shift >= 0; shift -= 8) {
            ok = rf_decode__add(out, size, &used, " %02X", (unsigned)((code->value >> shift) & 0xFF));
        }
        ok = ok && rf_decode__add(out, size, &used, "\nTE: %lu\n", (unsigned long)code->pulse_us);
        return ok ? used : 0;
    }
    ok = ok && rf_decode__add(out, size, &used, "Protocol: RAW\nRAW_Data:");
    for (size_t i = 0; ok && i < count; ++i) {
        if (i > 0 && i % RF_DECODE_RAW_PER_LINE == 0) ok = rf_decode__add(out, size, &used, "\nRAW_Data:");
        ok = ok && rf_decode__add(out, size, &used, " %ld", (long)pulses[i]);
    }
    ok = ok && rf_decode__add(out, size, &used, "\n");
    return ok ? used : 0;
}
