#include "rf_decode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rf_rcswitch.h"
#include "rtl_433_lite.h"

#define RF_DECODE_SLACK_US (2 * BRUCE_RF_SAMPLE_US)
#define RF_DECODE_LAST_GAP_US 20000 /* rtl_433 ends a package on a long gap. */

typedef struct {
    bruce_rf_code_t *code;
    bool found;
} rf_decode_sink_t;

/* Bruce's names for RCSwitch's protocols (rf_legacy_migrate.cpp). */
static void rf_decode__rcswitch_name(int protocol, char *out, size_t size) {
    if (protocol == 1) snprintf(out, size, "Princeton");
    else if (protocol == 6) snprintf(out, size, "Holtek_HT12");
    else snprintf(out, size, "RcSwitch_%d", protocol);
}

/* The other way: 0 when `name` isn't one of them. */
static int rf_decode__rcswitch_number(const char *name) {
    if (strcmp(name, "Princeton") == 0) return 1;
    if (strcmp(name, "Holtek_HT12") == 0) return 6;
    if (strncmp(name, "RcSwitch_", 9) == 0) return atoi(name + 9);
    return 0;
}

size_t rf__encode(const bruce_rf_code_t *code, int32_t *out_pulses, size_t max) {
    if (code == NULL || out_pulses == NULL) return 0;
    rf_rcswitch_code_t rcswitch = {
        .protocol = code->rcswitch != 0 ? code->rcswitch : rf_decode__rcswitch_number(code->protocol),
        .pulse_us = code->pulse_us,
        .bits = code->bits,
        .value = code->code,
    };
    return rf_rcswitch__encode(&rcswitch, out_pulses, max);
}

static bool rf_decode__rcswitch(const bruce_rf_burst_t *burst, bruce_rf_code_t *out) {
    rf_rcswitch_code_t code = {0};
    if (!rf_rcswitch__decode(burst->pulses, burst->count, RF_DECODE_SLACK_US, &code)) return false;
    *out = (bruce_rf_code_t){
        .rcswitch = (uint8_t)code.protocol, .bits = code.bits, .pulse_us = (uint16_t)code.pulse_us, .code = code.value
    };
    rf_decode__rcswitch_name(code.protocol, out->protocol, sizeof(out->protocol));
    uint32_t high = (uint32_t)(code.value >> 32), low = (uint32_t)code.value;
    char hex[20];
    if (high != 0) snprintf(hex, sizeof(hex), "%lX%08lX", (unsigned long)high, (unsigned long)low);
    else snprintf(hex, sizeof(hex), "%lX", (unsigned long)low);
    snprintf(out->details, sizeof(out->details), "%u bit %s TE %lu", code.bits, hex, (unsigned long)code.pulse_us);
    return true;
}

static void rf_decode__append(char *out, size_t size, const char *key, const char *value) {
    size_t used = strlen(out);
    if (used < size) snprintf(out + used, size - used, "%s%s=%s", used > 0 ? " " : "", key, value);
}

/* rtl_433's fields as "key=value", leaving out the model (the protocol)
 * and the integrity check. */
static void rf_decode__fields(const data_t *data, char *out, size_t size) {
    out[0] = '\0';
    for (const data_t *field = data; field != NULL; field = field->next) {
        if (strcmp(field->key, "model") == 0 || strcmp(field->key, "mic") == 0) continue;
        char value[24];
        const char *format = field->format;
        if (field->type == DATA_INT) snprintf(value, sizeof(value), format != NULL ? format : "%d", field->value.v_int);
        else if (field->type == DATA_DOUBLE) snprintf(value, sizeof(value), format != NULL ? format : "%.1f", field->value.v_dbl);
        else if (field->type == DATA_STRING) snprintf(value, sizeof(value), "%s", (const char *)field->value.v_ptr);
        else continue;
        rf_decode__append(out, size, field->key, value);
    }
}

static const char *rf_decode__model(const data_t *data, const char *fallback) {
    for (const data_t *field = data; field != NULL; field = field->next) {
        if (field->type == DATA_STRING && strcmp(field->key, "model") == 0) return field->value.v_ptr;
    }
    return fallback;
}

/* Keeps the first message; repeats of a frame decode again. */
static void rf_decode__rtl_433_output(void *context, char const *name, data_t *data) {
    rf_decode_sink_t *sink = context;
    if (!sink->found) {
        sink->found = true;
        *sink->code = (bruce_rf_code_t){0};
        snprintf(sink->code->protocol, sizeof(sink->code->protocol), "%s", rf_decode__model(data, name));
        rf_decode__fields(data, sink->code->details, sizeof(sink->code->details));
    }
    data_free(data);
}

static void rf_decode__pulse_data(const bruce_rf_burst_t *burst, pulse_data_t *out) {
    memset(out, 0, sizeof(*out));
    out->sample_rate = 1000000; /* One sample per us. */
    unsigned n = 0;
    for (size_t i = 0; i < burst->count && n < PD_MAX_PULSES; ++i) {
        if (burst->pulses[i] > 0) out->pulse[n] = burst->pulses[i];
        else if (i > 0) out->gap[n++] = -burst->pulses[i];
    }
    if (n < PD_MAX_PULSES && burst->count > 0 && burst->pulses[burst->count - 1] > 0) out->gap[n++] = RF_DECODE_LAST_GAP_US;
    out->num_pulses = n;
}

static bool rf_decode__rtl_433(const pulse_data_t *pulses, bruce_rf_code_t *out) {
    rf_decode_sink_t sink = {.code = out};
    (void)rtl_433_lite_decode(pulses, rf_decode__rtl_433_output, &sink);
    return sink.found;
}

/* rtl_433's decoders first, as they check the message; then RCSwitch,
 * whose codes Bruce saves as .sub files. */
void rf_decode__burst(bruce_rf_burst_t *burst, pulse_data_t *scratch) {
    rf_decode__pulse_data(burst, scratch);
    burst->decoded = rf_decode__rtl_433(scratch, &burst->code) || rf_decode__rcswitch(burst, &burst->code);
    if (!burst->decoded) burst->code = (bruce_rf_code_t){0};
}
