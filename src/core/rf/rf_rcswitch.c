#include "rf_rcswitch.h"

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
} rf_rcswitch_protocol_t;

static const rf_rcswitch_protocol_t RF_RCSWITCH_PROTOCOLS[] = {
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
#define RF_RCSWITCH_PROTOCOL_COUNT (sizeof(RF_RCSWITCH_PROTOCOLS) / sizeof(RF_RCSWITCH_PROTOCOLS[0]))
#define RF_RCSWITCH_SEPARATION_US 4300 /* nSeparationLimit */
#define RF_RCSWITCH_TOLERANCE 60       /* nReceiveTolerance, % of the pulse length. */
#define RF_RCSWITCH_GAP_MATCH_US 200   /* RCSwitch's limit between a frame's gap and the next. */

/* A duration, whether on or off. */
static uint32_t rf_rcswitch__at(const int32_t *pulses, size_t i) { return (uint32_t)abs(pulses[i]); }

static uint32_t rf_rcswitch__diff(uint32_t a, uint32_t b) { return a > b ? a - b : b - a; }

/* receiveProtocol(): `timings[0]` is the gap that starts the frame, then
 * the data's pairs, then the next frame's sync before its gap. Unlike
 * RCSwitch, each pair is the nearer of 0 and 1, within the tolerance plus
 * `slack_us`, and the pulse length comes from the whole frame. With the
 * levels known, it also checks the gap is off (on when inverted) and the
 * sync's short part, which keeps a bad frame from passing as another
 * protocol. `before` is the time before the gap, 0 when none. */
static bool rf_rcswitch__frame(const rf_rcswitch_protocol_t *protocol, int32_t before, const int32_t *timings,
                             size_t count, uint32_t slack_us, rf_rcswitch_code_t *out) {
    if (count <= 7 || (timings[0] > 0) != protocol->inverted) return false;
    uint32_t sync = protocol->sync[0] > protocol->sync[1] ? protocol->sync[0] : protocol->sync[1];
    uint32_t delay = rf_rcswitch__at(timings, 0) / sync;
    uint32_t tolerance = delay * RF_RCSWITCH_TOLERANCE / 100 + slack_us;
    if (!protocol->inverted && before != 0 &&
        rf_rcswitch__diff((uint32_t)abs(before), delay * protocol->sync[0]) >= tolerance) {
        return false;
    }
    if (protocol->inverted && rf_rcswitch__diff(rf_rcswitch__at(timings, 1), delay * protocol->sync[1]) >= tolerance) {
        return false;
    }
    uint64_t value = 0;
    uint32_t total_us = 0, units = 0;
    for (size_t i = protocol->inverted ? 2 : 1; i < count - 1; i += 2) {
        uint32_t high = rf_rcswitch__at(timings, i), low = rf_rcswitch__at(timings, i + 1);
        uint32_t zero = rf_rcswitch__diff(high, delay * protocol->zero[0]) + rf_rcswitch__diff(low, delay * protocol->zero[1]);
        uint32_t one = rf_rcswitch__diff(high, delay * protocol->one[0]) + rf_rcswitch__diff(low, delay * protocol->one[1]);
        const uint8_t *pattern = one < zero ? protocol->one : protocol->zero;
        if (rf_rcswitch__diff(high, delay * pattern[0]) >= tolerance || rf_rcswitch__diff(low, delay * pattern[1]) >= tolerance) {
            return false;
        }
        value = value << 1 | (one < zero);
        total_us += high + low;
        units += pattern[0] + pattern[1];
    }
    size_t bits = (count - 1) / 2;
    if (bits > 64 || units == 0) return false;
    *out = (rf_rcswitch_code_t){.pulse_us = (total_us + units / 2) / units, .bits = (uint8_t)bits, .value = value};
    return true;
}

/* The first protocol that decodes the frame from gap `start` to the next
 * gap of the same level; false when none does or the capture cut it off. */
static bool rf_rcswitch__frame_at(const int32_t *pulses, size_t count, size_t start, uint32_t slack_us,
                                rf_rcswitch_code_t *out) {
    size_t end = start + 1;
    while (end < count && (rf_rcswitch__at(pulses, end) <= RF_RCSWITCH_SEPARATION_US || (pulses[end] > 0) != (pulses[start] > 0))) {
        end++;
    }
    if (end >= count) return false;
    /* As RCSwitch: the next gap as long as this one, or the frame was held up. */
    if (rf_rcswitch__diff(rf_rcswitch__at(pulses, end), rf_rcswitch__at(pulses, start)) >= RF_RCSWITCH_GAP_MATCH_US + slack_us) {
        return false;
    }
    for (size_t p = 0; p < RF_RCSWITCH_PROTOCOL_COUNT; ++p) {
        if (rf_rcswitch__frame(&RF_RCSWITCH_PROTOCOLS[p], start > 0 ? pulses[start - 1] : 0, pulses + start, end - start,
                             slack_us, out)) {
            out->protocol = (int)p + 1;
            return true;
        }
    }
    return false;
}

static bool rf_rcswitch__same(const rf_rcswitch_code_t *a, const rf_rcswitch_code_t *b) {
    return a->protocol == b->protocol && a->bits == b->bits && a->value == b->value;
}

/* A remote repeats its frame, so the code is what most frames agree on: a
 * frame with a bad reading can pass as another protocol or fewer bits. Two
 * frames must agree, unless just the one frame decodes.
 * Each gap starts a frame of its own, so one that isn't a real gap (the
 * capture held up) doesn't hide the frames after it. */
bool rf_rcswitch__decode(const int32_t *pulses, size_t count, uint32_t slack_us, rf_rcswitch_code_t *out_code) {
    size_t best_votes = 0, decoded = 0;
    for (size_t start = 0; start < count; ++start) {
        if (rf_rcswitch__at(pulses, start) <= RF_RCSWITCH_SEPARATION_US) continue;
        rf_rcswitch_code_t code;
        if (rf_rcswitch__frame_at(pulses, count, start, slack_us, &code)) {
            decoded++;
            size_t votes = 0;
            for (size_t other = 0; other < count; ++other) {
                if (rf_rcswitch__at(pulses, other) <= RF_RCSWITCH_SEPARATION_US) continue;
                rf_rcswitch_code_t again;
                if (rf_rcswitch__frame_at(pulses, count, other, slack_us, &again) && rf_rcswitch__same(&code, &again)) {
                    votes++;
                }
            }
            if (votes > best_votes || (votes == best_votes && code.bits > out_code->bits)) {
                best_votes = votes;
                *out_code = code;
            }
        }
    }
    return best_votes >= 2 || (best_votes == 1 && decoded == 1);
}

/* transmit(): high then low, swapped when inverted. */
static void rf_rcswitch__pair(const rf_rcswitch_protocol_t *protocol, uint32_t pulse_us, const uint8_t pair[2],
                              int32_t *out) {
    int32_t first = (int32_t)(pulse_us * pair[0]), second = (int32_t)(pulse_us * pair[1]);
    out[0] = protocol->inverted ? -first : first;
    out[1] = protocol->inverted ? second : -second;
}

size_t rf_rcswitch__encode(const rf_rcswitch_code_t *code, int32_t *out, size_t max) {
    if (code->protocol < 1 || code->protocol > (int)RF_RCSWITCH_PROTOCOL_COUNT || code->bits == 0 || code->bits > 64) {
        return 0;
    }
    size_t count = 2u * code->bits + 2u;
    if (count > max) return 0;
    const rf_rcswitch_protocol_t *protocol = &RF_RCSWITCH_PROTOCOLS[code->protocol - 1];
    uint32_t pulse_us = code->pulse_us != 0 ? code->pulse_us : protocol->pulse_us;
    for (uint8_t i = 0; i < code->bits; ++i) {
        bool one = (code->value >> (code->bits - 1 - i)) & 1u;
        rf_rcswitch__pair(protocol, pulse_us, one ? protocol->one : protocol->zero, out + 2u * i);
    }
    rf_rcswitch__pair(protocol, pulse_us, protocol->sync, out + count - 2);
    return count;
}
