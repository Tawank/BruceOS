#include "ir.h"

#include "core_sdk/ir.h"
#include "core_sdk/permission.h"
#include "core_sdk/storage.h"
#include "core/process/process.h"
#include "hal/hal_gpio.h"
#include "hal/hal_ir.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "freertos/FreeRTOS.h" // IWYU pragma: export
#include "freertos/semphr.h"

#define IR_RX_SYMBOLS ((BRUCE_IR_MAX_RAW_TIMINGS + 1u) / 2u)
#define IR_FILE_MAX_SIZE (64u * 1024u)

#define IR_LISTEN_MIN_SYMBOLS 6 /* Fewer: a NEC repeat frame, or noise. */

/* The process listening (ir__listen_start()), and its symbols buffer. */
static bruce_process_id_t s_listener = BRUCE_PROCESS_ID_INVALID;
static bruce_resource_id_t s_listen_resource = BRUCE_RESOURCE_ID_INVALID;
static rmt_symbol_word_t *s_listen_symbols;

static StaticSemaphore_t s_ir_mutex_storage;
static SemaphoreHandle_t s_ir_mutex;
static portMUX_TYPE s_ir_init_mux = portMUX_INITIALIZER_UNLOCKED;

/* board.c's "ir" device. */
static const hal_device_t *ir__device(void) { return hal_device_find("ir"); }

static int ir__pin(const char *role) { return hal_pin_soc_gpio(hal_device_pin(ir__device(), role)); }

int ir__tx_pin(void) { return ir__pin("tx"); }

int ir__rx_pin(void) { return ir__pin("rx"); }

static void ir__ensure_mutex(void) {
    if (s_ir_mutex != NULL) return;
    portENTER_CRITICAL(&s_ir_init_mux);
    if (s_ir_mutex == NULL) { s_ir_mutex = xSemaphoreCreateMutexStatic(&s_ir_mutex_storage); }
    portEXIT_CRITICAL(&s_ir_init_mux);
}

static bool ir__lock(void) {
    ir__ensure_mutex();
    return xSemaphoreTake(s_ir_mutex, pdMS_TO_TICKS(1000)) == pdTRUE;
}

static void ir__unlock(void) { xSemaphoreGive(s_ir_mutex); }

static bruce_result_t ir__transmit_raw_with_duty(
    const uint32_t *timings_us, size_t timing_count, uint32_t frequency_hz, float duty_cycle, uint8_t repeats
) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_IR);
    if (permission != BRUCE_OK) return permission;
    if (timings_us == NULL || timing_count < 2 || timing_count > BRUCE_IR_MAX_RAW_TIMINGS ||
        (frequency_hz != 0 && (frequency_hz < 20000 || frequency_hz > 100000)) || duty_cycle <= 0.0f ||
        duty_cycle >= 1.0f) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (!ir__lock()) return BRUCE_ERR_BUSY;

    typedef struct {
        uint8_t level;
        uint64_t duration;
    } ir_run_t;
    ir_run_t *runs = calloc(BRUCE_IR_MAX_RAW_TIMINGS, sizeof(*runs));
    if (runs == NULL) {
        ir__unlock();
        return BRUCE_ERR_NO_MEMORY;
    }
    size_t run_count = 0;
    for (size_t i = 0; i < timing_count; ++i) {
        uint32_t duration = timings_us[i];
        uint8_t level = (uint8_t)((i & 1u) == 0);
        if (duration == 0) continue;
        if (run_count > 0 && runs[run_count - 1u].level == level) runs[run_count - 1u].duration += duration;
        else runs[run_count++] = (ir_run_t){.level = level, .duration = duration};
    }
    if (run_count == 0) {
        free(runs);
        ir__unlock();
        return BRUCE_ERR_INVALID_ARGUMENT;
    }

    size_t chunk_count = 0;
    for (size_t i = 0; i < run_count; ++i) { chunk_count += (size_t)((runs[i].duration + 32766u) / 32767u); }
    size_t symbol_count = (chunk_count + 1u) / 2u;
    rmt_symbol_word_t *symbols = calloc(symbol_count, sizeof(*symbols));
    if (symbols == NULL) {
        free(runs);
        ir__unlock();
        return BRUCE_ERR_NO_MEMORY;
    }
    size_t chunk = 0;
    for (size_t i = 0; i < run_count; ++i) {
        uint64_t remaining = runs[i].duration;
        while (remaining > 0) {
            uint16_t duration = (uint16_t)(remaining > 32767u ? 32767u : remaining);
            rmt_symbol_word_t *symbol = &symbols[chunk / 2u];
            if ((chunk & 1u) == 0) {
                symbol->level0 = runs[i].level;
                symbol->duration0 = duration;
            } else {
                symbol->level1 = runs[i].level;
                symbol->duration1 = duration;
            }
            remaining -= duration;
            ++chunk;
        }
    }
    if ((chunk & 1u) != 0) {
        symbols[chunk / 2u].level1 = (uint8_t)!runs[run_count - 1u].level;
        symbols[chunk / 2u].duration1 = 1;
    }

    bruce_result_t result = hal_ir_transmit(ir__device(), symbols, symbol_count, frequency_hz, duty_cycle, repeats);
    free(symbols);
    free(runs);
    ir__unlock();
    return result;
}

bruce_result_t
ir__transmit_raw(const uint32_t *timings_us, size_t timing_count, uint32_t frequency_hz, uint8_t repeats) {
    return ir__transmit_raw_with_duty(timings_us, timing_count, frequency_hz, 0.33f, repeats);
}

bruce_result_t ir__transmit_code(const bruce_ir_code_t *code, uint8_t repeats) {
    if (code == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (code->type == IR_CODE_PARSED_VALUE) {
        return ir__transmit(code->value, code->protocol, code->bits, repeats);
    }
    if (code->type == IR_CODE_PARSED_ADDRESS) {
        return ir__transmit_parsed(code->protocol, code->address, code->command, repeats);
    }
    if (code->type == IR_CODE_RAW) {
        return ir__transmit_raw_with_duty(
            code->data, code->data_count, code->frequency_hz, code->duty_cycle, repeats
        );
    }
    return BRUCE_ERR_INVALID_ARGUMENT;
}

static bool
ir__append_pair(rmt_symbol_word_t *symbols, size_t capacity, size_t *count, uint16_t mark, uint16_t space) {
    if (*count >= capacity) return false;
    symbols[*count] = (rmt_symbol_word_t){
        .level0 = 1,
        .duration0 = mark,
        .level1 = 0,
        .duration1 = space,
    };
    (*count)++;
    return true;
}

static bruce_result_t ir__encode_nec(
    uint32_t data, uint8_t bits, uint16_t leader_mark, uint16_t leader_space, rmt_symbol_word_t *symbols,
    size_t capacity, size_t *out_count
) {
    if (bits == 0 || bits > 32 || !ir__append_pair(symbols, capacity, out_count, leader_mark, leader_space)) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    for (int bit = bits - 1; bit >= 0; --bit) {
        if (!ir__append_pair(symbols, capacity, out_count, 560, (data & (1u << bit)) ? 1690 : 560)) {
            return BRUCE_ERR_RESOURCE_LIMIT;
        }
    }
    return ir__append_pair(symbols, capacity, out_count, 560, 1) ? BRUCE_OK : BRUCE_ERR_RESOURCE_LIMIT;
}

static bruce_result_t ir__encode_sony_frame(
    uint32_t data, uint8_t bits, rmt_symbol_word_t *symbols, size_t capacity, size_t *out_count
) {
    if (bits == 0 || bits > 32 || !ir__append_pair(symbols, capacity, out_count, 2400, 600)) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    for (uint8_t bit = 0; bit < bits; ++bit) {
        if (!ir__append_pair(symbols, capacity, out_count, (data & (1u << bit)) ? 1200 : 600, 600)) {
            return BRUCE_ERR_RESOURCE_LIMIT;
        }
    }
    uint32_t frame_duration = 3000;
    for (uint8_t bit = 0; bit < bits; ++bit) frame_duration += (data & (1u << bit)) ? 1800 : 1200;
    uint32_t gap = frame_duration < 45000 ? 45000 - frame_duration : 600;
    symbols[*out_count - 1].duration1 = (uint16_t)(symbols[*out_count - 1].duration1 + gap);
    return BRUCE_OK;
}

bruce_result_t ir__transmit(const char *data_hex, const char *protocol, uint8_t bits, uint8_t repeats) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_IR);
    if (permission != BRUCE_OK) return permission;
    if (data_hex == NULL || data_hex[0] == '\0' || protocol == NULL || protocol[0] == '\0') {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    char *end = NULL;
    unsigned long long parsed = strtoull(data_hex, &end, 16);
    if (end == data_hex || *end != '\0' || parsed > UINT32_MAX) return BRUCE_ERR_INVALID_ARGUMENT;

    rmt_symbol_word_t symbols[128] = {0};
    size_t symbol_count = 0;
    bruce_result_t result;
    if (strcasecmp(protocol, "NEC") == 0 || strcasecmp(protocol, "NECext") == 0 ||
        strcasecmp(protocol, "Samsung32") == 0) {
        bool samsung = strcasecmp(protocol, "Samsung32") == 0;
        result =
            ir__encode_nec((uint32_t)parsed, bits, samsung ? 4500 : 9000, 4500, symbols, 128, &symbol_count);
    } else if (
        strcasecmp(protocol, "SIRC") == 0 || strcasecmp(protocol, "SIRC15") == 0 ||
        strcasecmp(protocol, "SIRC20") == 0 || strcasecmp(protocol, "SONY") == 0
    ) {
        if (strcasecmp(protocol, "SIRC") == 0) bits = 12;
        else if (strcasecmp(protocol, "SIRC15") == 0) bits = 15;
        else if (strcasecmp(protocol, "SIRC20") == 0) bits = 20;
        result = BRUCE_OK;
        for (int frame = 0; frame < 3 && result == BRUCE_OK; ++frame) {
            result = ir__encode_sony_frame((uint32_t)parsed, bits, symbols, 128, &symbol_count);
        }
    } else {
        return BRUCE_ERR_UNSUPPORTED;
    }
    if (result != BRUCE_OK) return result;
    if (!ir__lock()) return BRUCE_ERR_BUSY;
    result = hal_ir_transmit(ir__device(), symbols, symbol_count, BRUCE_IR_DEFAULT_FREQUENCY_HZ, 0.33f, repeats);
    ir__unlock();
    return result;
}

static bool ir__duration_near(uint32_t duration, uint32_t expected) {
    uint32_t tolerance = expected / 4u;
    return duration >= expected - tolerance && duration <= expected + tolerance;
}

static bool ir__decode_nec(const rmt_symbol_word_t *symbols, size_t count, uint32_t *out_data) {
    if (count < 34 || !ir__duration_near(symbols[0].duration0, 9000) ||
        !ir__duration_near(symbols[0].duration1, 4500))
        return false;
    uint32_t data = 0;
    for (size_t i = 0; i < 32; ++i) {
        const rmt_symbol_word_t *symbol = &symbols[i + 1];
        if (!ir__duration_near(symbol->duration0, 560)) return false;
        data <<= 1;
        if (ir__duration_near(symbol->duration1, 1690)) data |= 1u;
        else if (!ir__duration_near(symbol->duration1, 560)) return false;
    }
    *out_data = data;
    return true;
}

typedef enum {
    IR__FORMAT_DECODED, /* NEC, else BRUCE_ERR_UNSUPPORTED. */
    IR__FORMAT_RAW,
    IR__FORMAT_ANY,     /* NEC when it decodes, else raw. */
} ir__format_t;

/* `symbols` as a version-1 .ir file with one record named "Unknown". */
static bruce_result_t ir__format_record(
    const rmt_symbol_word_t *symbols, size_t symbol_count, ir__format_t format, char *out, size_t out_size
) {
    uint32_t data = 0;
    if (format != IR__FORMAT_RAW && ir__decode_nec(symbols, symbol_count, &data)) {
        int written = snprintf(
            out,
            out_size,
            "Filetype: IR signals file\nVersion: 1\n#\n#\nname: Unknown\n"
            "type: parsed\nprotocol: NEC\nbits: 32\nvalue: %08" PRIX32 "\n#\n",
            data
        );
        return written >= 0 && (size_t)written < out_size ? BRUCE_OK : BRUCE_ERR_RESOURCE_LIMIT;
    }
    if (format == IR__FORMAT_DECODED) return BRUCE_ERR_UNSUPPORTED;

    size_t used = 0;
    int written = snprintf(
        out,
        out_size,
        "Filetype: IR signals file\nVersion: 1\n#\n#\nname: Unknown\n"
        "type: raw\nfrequency: 38000\nduty_cycle: 0.330000\ndata:"
    );
    if (written < 0 || (size_t)written >= out_size) return BRUCE_ERR_RESOURCE_LIMIT;
    used = (size_t)written;
    for (size_t i = 0; i < symbol_count; ++i) {
        const rmt_symbol_word_t *symbol = &symbols[i];
        written = snprintf(out + used, out_size - used, " %u %u", symbol->duration0, symbol->duration1);
        if (written < 0 || (size_t)written >= out_size - used) return BRUCE_ERR_RESOURCE_LIMIT;
        used += (size_t)written;
    }
    written = snprintf(out + used, out_size - used, "\n#\n");
    return written >= 0 && (size_t)written < out_size - used ? BRUCE_OK : BRUCE_ERR_RESOURCE_LIMIT;
}

bruce_result_t ir__receive(bool raw, uint32_t timeout_ms, char *out, size_t out_size) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_IR);
    if (permission != BRUCE_OK) return permission;
    if (timeout_ms == 0 || out == NULL || out_size == 0) return BRUCE_ERR_INVALID_ARGUMENT;
    out[0] = '\0';
    if (!ir__lock()) return BRUCE_ERR_BUSY;
    if (s_listener != BRUCE_PROCESS_ID_INVALID) { /* The receiver is listening for someone. */
        ir__unlock();
        return BRUCE_ERR_BUSY;
    }

    rmt_symbol_word_t *symbols = calloc(IR_RX_SYMBOLS, sizeof(*symbols));
    size_t symbol_count = 0;
    bruce_result_t result = symbols != NULL
                                ? hal_ir_receive(ir__device(), timeout_ms, symbols, IR_RX_SYMBOLS, &symbol_count)
                                : BRUCE_ERR_NO_MEMORY;
    if (result == BRUCE_OK) {
        result = ir__format_record(
            symbols, symbol_count, raw ? IR__FORMAT_RAW : IR__FORMAT_DECODED, out, out_size
        );
    }
    free(symbols);
    ir__unlock();
    return result;
}

/* Under the lock. */
static void ir__listen_end_locked(void) {
    hal_ir_listen_stop(ir__device());
    free(s_listen_symbols);
    s_listen_symbols = NULL;
    s_listener = BRUCE_PROCESS_ID_INVALID;
    s_listen_resource = BRUCE_RESOURCE_ID_INVALID;
}

/* The listener exited without ir__listen_stop(). */
static void ir__listen_cleanup(void *context) {
    (void)context;
    ir__ensure_mutex();
    xSemaphoreTake(s_ir_mutex, portMAX_DELAY);
    if (s_listener != BRUCE_PROCESS_ID_INVALID) ir__listen_end_locked();
    ir__unlock();
}

bruce_result_t ir__listen_start(void) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_IR);
    if (result != BRUCE_OK) return result;
    bruce_process_id_t caller = process__current_id();
    if (!ir__lock()) return BRUCE_ERR_BUSY;
    if (s_listener != BRUCE_PROCESS_ID_INVALID) {
        result = s_listener == caller ? BRUCE_OK : BRUCE_ERR_BUSY;
        ir__unlock();
        return result;
    }
    s_listen_symbols = calloc(IR_RX_SYMBOLS, sizeof(*s_listen_symbols));
    result = s_listen_symbols != NULL ? hal_ir_listen_start(ir__device()) : BRUCE_ERR_NO_MEMORY;
    if (result != BRUCE_OK) {
        free(s_listen_symbols);
        s_listen_symbols = NULL;
        ir__unlock();
        return result;
    }
    s_listener = caller;
    ir__unlock();
    /* Outside the lock: process teardown runs the cleanup under the registry's. */
    bruce_resource_id_t resource = process_registry__resource_register(ir__listen_cleanup, NULL);
    if (!ir__lock()) return BRUCE_ERR_BUSY;
    if (resource == BRUCE_RESOURCE_ID_INVALID) {
        if (s_listener == caller) ir__listen_end_locked();
        result = BRUCE_ERR_RESOURCE_LIMIT;
    } else {
        s_listen_resource = resource;
    }
    ir__unlock();
    return result;
}

bruce_result_t ir__listen_take(char *out, size_t out_size) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_IR);
    if (result != BRUCE_OK) return result;
    if (out == NULL || out_size == 0) return BRUCE_ERR_INVALID_ARGUMENT;
    out[0] = '\0';
    if (!ir__lock()) return BRUCE_ERR_BUSY;
    if (s_listener != process__current_id()) {
        ir__unlock();
        return BRUCE_ERR_INVALID_STATE;
    }
    for (;;) {
        size_t count = 0;
        result = hal_ir_listen_take(ir__device(), s_listen_symbols, IR_RX_SYMBOLS, &count);
        if (result == BRUCE_ERR_RESOURCE_LIMIT) result = BRUCE_OK; /* Its start: enough to send again. */
        if (result != BRUCE_OK) break;
        if (count < IR_LISTEN_MIN_SYMBOLS) continue;
        result = ir__format_record(s_listen_symbols, count, IR__FORMAT_ANY, out, out_size);
        break;
    }
    ir__unlock();
    return result;
}

bruce_result_t ir__listen_stop(void) {
    if (!ir__lock()) return BRUCE_ERR_BUSY;
    if (s_listener != process__current_id()) {
        ir__unlock();
        return BRUCE_ERR_INVALID_STATE;
    }
    bruce_resource_id_t resource = s_listen_resource;
    ir__listen_end_locked();
    ir__unlock();
    if (resource != BRUCE_RESOURCE_ID_INVALID) (void)process_registry__resource_release(resource);
    return BRUCE_OK;
}

static char *ir__trim(char *text) {
    while (isspace((unsigned char)*text)) text++;
    char *end = text + strlen(text);
    while (end > text && isspace((unsigned char)end[-1])) *--end = '\0';
    return text;
}

static uint32_t ir__parse_hex_bytes_le(const char *text) {
    uint32_t value = 0;
    unsigned int byte = 0;
    for (unsigned int index = 0; index < 4 && text != NULL && *text != '\0'; ++index) {
        while (*text == ' ' || *text == '\t') text++;
        if (sscanf(text, "%2x", &byte) != 1) break;
        value |= (uint32_t)(byte & 0xffu) << (index * 8u);
        for (int digit = 0; digit < 2 && isxdigit((unsigned char)*text); ++digit) text++;
    }
    return value;
}

static bool ir__normalize_hex(const char *text, char *out, size_t out_size) {
    if (text == NULL || out_size < 2) return false;
    size_t used = 0;
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) text += 2;
    while (*text != '\0') {
        if (isxdigit((unsigned char)*text)) {
            if (used + 1 >= out_size) return false;
            out[used++] = *text;
        } else if (!isspace((unsigned char)*text)) {
            return false;
        }
        text++;
    }
    out[used] = '\0';
    return used > 0;
}

/* A Flipper record's address and command as the frame ir__transmit() sends. */
static bruce_result_t ir__parsed_frame(
    const char *protocol, const char *address_hex, const char *command_hex, uint32_t *out_frame, uint8_t *out_bits
) {
    if (protocol == NULL || address_hex == NULL || command_hex == NULL) { return BRUCE_ERR_INVALID_ARGUMENT; }
    char normalized_address[9];
    char normalized_command[9];
    if (!ir__normalize_hex(address_hex, normalized_address, sizeof(normalized_address)) ||
        !ir__normalize_hex(command_hex, normalized_command, sizeof(normalized_command))) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    uint32_t address = ir__parse_hex_bytes_le(normalized_address);
    uint32_t command = ir__parse_hex_bytes_le(normalized_command);
    uint8_t address_byte = (uint8_t)address;
    uint8_t command_byte = (uint8_t)command;
    uint32_t frame;
    uint8_t bits = 32;
    if (strncasecmp(protocol, "SIRC", 4) == 0 || strcasecmp(protocol, "SONY") == 0) {
        frame = ((address & 0x1fffu) << 7) | (command & 0x7fu);
        bits = strcasecmp(protocol, "SIRC15") == 0 ? 15 : strcasecmp(protocol, "SIRC20") == 0 ? 20 : 12;
    } else if (strcasecmp(protocol, "NECext") == 0) {
        frame = ((address & 0xffffu) << 16) | ((uint32_t)command_byte << 8) | (uint8_t)~command_byte;
    } else if (strcasecmp(protocol, "Samsung32") == 0) {
        frame = ((uint32_t)address_byte << 24) | ((uint32_t)address_byte << 16) |
                ((uint32_t)command_byte << 8) | (uint8_t)~command_byte;
    } else if (strcasecmp(protocol, "NEC") == 0) {
        frame = ((uint32_t)address_byte << 24) | ((uint32_t)(uint8_t)~address_byte << 16) |
                ((uint32_t)command_byte << 8) | (uint8_t)~command_byte;
    } else {
        return BRUCE_ERR_UNSUPPORTED;
    }
    *out_frame = frame;
    *out_bits = bits;
    return BRUCE_OK;
}

bruce_result_t
ir__transmit_parsed(const char *protocol, const char *address_hex, const char *command_hex, uint8_t repeats) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_IR);
    if (permission != BRUCE_OK) return permission;
    uint32_t frame = 0;
    uint8_t bits = 0;
    bruce_result_t result = ir__parsed_frame(protocol, address_hex, command_hex, &frame, &bits);
    if (result != BRUCE_OK) return result;
    char payload[9];
    snprintf(payload, sizeof(payload), "%08" PRIX32, frame);
    return ir__transmit(payload, protocol, bits, repeats);
}

/* One record's fields, as views into its text; `length` 0 when absent. */
typedef struct {
    const char *start;
    size_t length;
} ir__field_t;

typedef struct {
    ir__field_t type, protocol, value, address, command, data;
} ir__record_fields_t;

/* The first record's fields; a second record's "name:" ends it. */
static void ir__record_fields(const char *record, ir__record_fields_t *out) {
    memset(out, 0, sizeof(*out));
    bool named = false;
    for (const char *line = record; line != NULL && *line != '\0';) {
        const char *end = strchr(line, '\n');
        size_t length = end != NULL ? (size_t)(end - line) : strlen(line);
        const char *colon = memchr(line, ':', length);
        if (colon != NULL) {
            size_t key_length = (size_t)(colon - line);
            const char *field = colon + 1;
            while (field < line + length && isspace((unsigned char)*field)) field++;
            size_t field_length = (size_t)(line + length - field);
            while (field_length > 0 && isspace((unsigned char)field[field_length - 1])) field_length--;
            ir__field_t value = {field, field_length};
#define IR__KEY(name) (key_length == sizeof(name) - 1 && strncasecmp(line, name, key_length) == 0)
            if (IR__KEY("name")) {
                if (named) break;
                named = true;
            } else if (IR__KEY("type")) out->type = value;
            else if (IR__KEY("protocol")) out->protocol = value;
            else if (IR__KEY("value") || IR__KEY("state")) out->value = value;
            else if (IR__KEY("address")) out->address = value;
            else if (IR__KEY("command")) out->command = value;
            else if (IR__KEY("data")) out->data = value;
#undef IR__KEY
        }
        line = end != NULL ? end + 1 : NULL;
    }
}

static bool ir__field_copy(const ir__field_t *field, char *out, size_t size) {
    if (field->length == 0 || field->length >= size) return false;
    memcpy(out, field->start, field->length);
    out[field->length] = '\0';
    return true;
}

/* A parsed record's frame: its value, or its address and command. */
static bool ir__record_frame(const ir__record_fields_t *fields, uint32_t *out_frame) {
    char text[24];
    if (ir__field_copy(&fields->value, text, sizeof(text))) {
        char hex[17];
        if (!ir__normalize_hex(text, hex, sizeof(hex))) return false;
        *out_frame = (uint32_t)strtoull(hex, NULL, 16);
        return true;
    }
    char protocol[16], address[24], command[24];
    uint8_t bits = 0;
    return ir__field_copy(&fields->protocol, protocol, sizeof(protocol)) &&
           ir__field_copy(&fields->address, address, sizeof(address)) &&
           ir__field_copy(&fields->command, command, sizeof(command)) &&
           ir__parsed_frame(protocol, address, command, out_frame, &bits) == BRUCE_OK;
}

/* The next timing in [*at, end), moving past it; false at its end. */
static bool ir__next_timing(const char **at, const char *end, unsigned long *out) {
    while (*at < end && isspace((unsigned char)**at)) (*at)++;
    if (*at >= end || !isdigit((unsigned char)**at)) return false;
    char *next = NULL;
    *out = strtoul(*at, &next, 10);
    *at = next;
    return true;
}

/* Raw timings alike within a quarter (and 60 us); one may have a timing
 * more at the end, the gap a capture doesn't end with. */
static bool ir__raw_alike(const ir__field_t *a, const ir__field_t *b) {
    const char *x = a->start, *x_end = a->start + a->length;
    const char *y = b->start, *y_end = b->start + b->length;
    size_t compared = 0;
    unsigned long p = 0, q = 0;
    for (;;) {
        bool x_more = ir__next_timing(&x, x_end, &p), y_more = ir__next_timing(&y, y_end, &q);
        if (!x_more || !y_more) {
            if (x_more || y_more) { /* That one may be the last. */
                unsigned long extra = 0;
                if (x_more ? ir__next_timing(&x, x_end, &extra) : ir__next_timing(&y, y_end, &extra)) return false;
            }
            return compared >= 6;
        }
        unsigned long high = p > q ? p : q, low = p > q ? q : p;
        if (high - low > high / 4u + 60u) return false;
        compared++;
    }
}

bool ir__record_matches(const char *record, const char *heard) {
    if (record == NULL || heard == NULL) return false;
    ir__record_fields_t a, b;
    ir__record_fields(record, &a);
    ir__record_fields(heard, &b);
    if (a.type.length == 0 || b.type.length == 0) return false;
    bool a_raw = a.type.length == 3 && strncasecmp(a.type.start, "raw", 3) == 0;
    bool b_raw = b.type.length == 3 && strncasecmp(b.type.start, "raw", 3) == 0;
    if (a_raw != b_raw) return false;
    if (a_raw) return a.data.length > 0 && b.data.length > 0 && ir__raw_alike(&a.data, &b.data);
    uint32_t a_frame = 0, b_frame = 0;
    return ir__record_frame(&a, &a_frame) && ir__record_frame(&b, &b_frame) && a_frame == b_frame;
}

static bruce_result_t ir__send_file_record(char *record, uint8_t repeats) {
    char *type = NULL;
    char *protocol = NULL;
    char *value = NULL;
    char *data = NULL;
    char *address = NULL;
    char *command = NULL;
    uint32_t frequency = BRUCE_IR_DEFAULT_FREQUENCY_HZ;
    uint8_t bits = 32;

    char *save = NULL;
    for (char *line = strtok_r(record, "\n", &save); line != NULL; line = strtok_r(NULL, "\n", &save)) {
        char *colon = strchr(line, ':');
        if (colon == NULL) continue;
        *colon = '\0';
        char *key = ir__trim(line);
        char *field = ir__trim(colon + 1);
        if (strcasecmp(key, "type") == 0) type = field;
        else if (strcasecmp(key, "protocol") == 0) protocol = field;
        else if (strcasecmp(key, "value") == 0 || strcasecmp(key, "state") == 0) value = field;
        else if (strcasecmp(key, "data") == 0) data = field;
        else if (strcasecmp(key, "address") == 0) address = field;
        else if (strcasecmp(key, "command") == 0) command = field;
        else if (strcasecmp(key, "frequency") == 0) frequency = (uint32_t)strtoul(field, NULL, 10);
        else if (strcasecmp(key, "bits") == 0) bits = (uint8_t)strtoul(field, NULL, 10);
    }
    if (type == NULL) return BRUCE_ERR_NOT_FOUND;
    if (strcasecmp(type, "parsed") == 0) {
        const char *payload = value != NULL ? value : data;
        char normalized[17];
        if (payload == NULL && address != NULL && command != NULL && protocol != NULL) {
            return ir__transmit_parsed(protocol, address, command, repeats);
        }
        if (payload != NULL && !ir__normalize_hex(payload, normalized, sizeof(normalized))) {
            return BRUCE_ERR_INVALID_ARGUMENT;
        }
        if (payload != NULL) payload = normalized;
        return ir__transmit(payload, protocol, bits, repeats);
    }
    if (strcasecmp(type, "raw") != 0 || data == NULL) return BRUCE_ERR_UNSUPPORTED;

    uint32_t *timings = calloc(BRUCE_IR_MAX_RAW_TIMINGS, sizeof(*timings));
    if (timings == NULL) return BRUCE_ERR_NO_MEMORY;
    size_t count = 0;
    char *timing_save = NULL;
    for (char *token = strtok_r(data, " ,\t\r", &timing_save); token != NULL;
         token = strtok_r(NULL, " ,\t\r", &timing_save)) {
        if (count >= BRUCE_IR_MAX_RAW_TIMINGS) {
            free(timings);
            return BRUCE_ERR_RESOURCE_LIMIT;
        }
        char *end = NULL;
        unsigned long duration = strtoul(token, &end, 10);
        if (end == token || *end != '\0' || duration > UINT32_MAX) {
            free(timings);
            return BRUCE_ERR_INVALID_ARGUMENT;
        }
        timings[count++] = (uint32_t)duration;
    }
    bruce_result_t result = ir__transmit_raw(timings, count, frequency, repeats);
    free(timings);
    return result;
}

static bruce_result_t ir__transmit_record_mutable(char *contents, uint8_t repeats) {
    bool sent = false;
    char *cursor = contents;
    while (*cursor != '\0') {
        char *delimiter = strstr(cursor, "\n#");
        if (delimiter == NULL) delimiter = cursor + strlen(cursor);
        char saved = *delimiter;
        *delimiter = '\0';
        bruce_result_t result = ir__send_file_record(cursor, repeats);
        if (result == BRUCE_OK) sent = true;
        else if (result != BRUCE_ERR_NOT_FOUND) return result;
        if (saved == '\0') break;
        cursor = delimiter + 2;
        while (*cursor == '\r' || *cursor == '\n' || *cursor == '#') cursor++;
    }
    return sent ? BRUCE_OK : BRUCE_ERR_NOT_FOUND;
}

bruce_result_t ir__transmit_record(const char *contents, uint8_t repeats) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_IR);
    if (permission != BRUCE_OK) return permission;
    if (contents == NULL || contents[0] == '\0') return BRUCE_ERR_INVALID_ARGUMENT;
    size_t length = strlen(contents);
    if (length > IR_FILE_MAX_SIZE) return BRUCE_ERR_RESOURCE_LIMIT;

    char *copy = malloc(length + 1u);
    if (copy == NULL) return BRUCE_ERR_NO_MEMORY;
    memcpy(copy, contents, length + 1u);

    bruce_result_t result = ir__transmit_record_mutable(copy, repeats);
    free(copy);
    return result;
}

bruce_result_t ir__transmit_file(const char *path, uint8_t repeats) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_IR);
    if (permission != BRUCE_OK) return permission;
    if (path == NULL || path[0] != '/' || strstr(path, "..") != NULL) return BRUCE_ERR_INVALID_PATH;

    bruce_file_id_t file = BRUCE_FILE_ID_INVALID;
    bruce_result_t result = storage__open(path, BRUCE_STORAGE_OPEN_READ, &file);
    if (result != BRUCE_OK) return result;
    uint64_t file_size = 0;
    result = storage__seek(file, 0, SEEK_END, &file_size);
    if (result == BRUCE_OK && file_size > IR_FILE_MAX_SIZE) result = BRUCE_ERR_RESOURCE_LIMIT;
    if (result == BRUCE_OK && file_size == 0) result = BRUCE_ERR_INVALID_ARGUMENT;
    if (result == BRUCE_OK) result = storage__seek(file, 0, SEEK_SET, NULL);
    if (result != BRUCE_OK) {
        storage__close(file);
        return result;
    }

    char *contents = malloc((size_t)file_size + 1u);
    if (contents == NULL) {
        storage__close(file);
        return BRUCE_ERR_NO_MEMORY;
    }
    size_t total = 0;
    while (total < (size_t)file_size) {
        size_t read_size = 0;
        result = storage__read(file, contents + total, (size_t)file_size - total, &read_size);
        if (result != BRUCE_OK) break;
        if (read_size == 0) {
            result = BRUCE_ERR_IO;
            break;
        }
        total += read_size;
    }
    if (result == BRUCE_OK) {
        char extra;
        size_t extra_size = 0;
        result = storage__read(file, &extra, 1, &extra_size);
        if (result == BRUCE_OK && extra_size != 0) result = BRUCE_ERR_RESOURCE_LIMIT;
    }
    (void)storage__close(file);
    if (result != BRUCE_OK) {
        free(contents);
        return result;
    }
    contents[total] = '\0';

    result = ir__transmit_record_mutable(contents, repeats);
    free(contents);
    return result;
}
