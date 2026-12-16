#include "rf_sub.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>

#include "core_sdk/memory.h"
#include "core_sdk/storage.h"

#define RF_SUB_DIR "/BruceRF"
#define RF_SUB_MAX 6144
#define RF_SUB_RAW_PER_LINE 512 /* Bruce's RAW_Data values per line. */

/* Appends to `out`; false once it doesn't fit. */
static bool rf_sub__add(char *out, size_t size, size_t *used, const char *format, ...) {
    va_list args;
    va_start(args, format);
    int n = vsnprintf(out + *used, size - *used, format, args);
    va_end(args);
    if (n < 0 || (size_t)n >= size - *used) return false;
    *used += (size_t)n;
    return true;
}

static bool rf_sub__key(const bruce_rf_code_t *code, char *out, size_t size, size_t *used) {
    bool ok = rf_sub__add(out, size, used, "Protocol: %s\nBit: %u\nKey:", code->protocol, code->bits);
    for (int shift = 56; ok && shift >= 0; shift -= 8) {
        ok = rf_sub__add(out, size, used, " %02X", (unsigned)((code->code >> shift) & 0xFF));
    }
    return ok && rf_sub__add(out, size, used, "\nTE: %u\n", (unsigned)code->pulse_us);
}

static bool rf_sub__raw(const bruce_rf_burst_t *burst, char *out, size_t size, size_t *used) {
    bool ok = rf_sub__add(out, size, used, "Protocol: RAW\nRAW_Data:");
    for (size_t i = 0; ok && i < burst->count; ++i) {
        if (i > 0 && i % RF_SUB_RAW_PER_LINE == 0) ok = rf_sub__add(out, size, used, "\nRAW_Data:");
        ok = ok && rf_sub__add(out, size, used, " %ld", (long)burst->pulses[i]);
    }
    return ok && rf_sub__add(out, size, used, "\n");
}

size_t rf_sub__format(const bruce_rf_burst_t *burst, char *out, size_t size) {
    size_t used = 0;
    bool ok = rf_sub__add(out, size, &used, "Filetype: Bruce SubGhz File\nVersion: 1\nFrequency: %lu\n",
                          (unsigned long)burst->frequency_khz * 1000ul) &&
              rf_sub__add(out, size, &used, "Preset: FuriHalSubGhzPresetOok270Async\n");
    if (burst->decoded && burst->code.rcswitch != 0) ok = ok && rf_sub__key(&burst->code, out, size, &used);
    else ok = ok && rf_sub__raw(burst, out, size, &used);
    return ok ? used : 0;
}

/* Named after the one burst's protocol, or "signals" for several. */
static bruce_result_t rf_sub__new_path(const bruce_rf_burst_t *const *bursts, size_t count, char *out_path,
                                       size_t path_size) {
    const bruce_rf_burst_t *burst = bursts[0];
    const char *name = count > 1 ? "signals" : burst->decoded && burst->code.rcswitch != 0 ? burst->code.protocol : "raw";
    (void)storage__mkdir(RF_SUB_DIR);
    bool exists = true;
    for (int n = 1; exists && n < 1000; ++n) {
        snprintf(out_path, path_size, "%s/%s_%d.sub", RF_SUB_DIR, name, n);
        if (storage__exists(out_path, &exists) != BRUCE_OK) return BRUCE_ERR_IO;
    }
    return exists ? BRUCE_ERR_RESOURCE_LIMIT : BRUCE_OK;
}

/* Each burst formatted in turn into one buffer and written on, so saving
 * many takes no more memory than saving one. */
bruce_result_t rf_sub__save_many(const bruce_rf_burst_t *const *bursts, size_t count, char *out_path, size_t path_size) {
    if (count == 0) return BRUCE_ERR_INVALID_ARGUMENT;
    char *text = memory__malloc(RF_SUB_MAX);
    if (text == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = rf_sub__new_path(bursts, count, out_path, path_size);
    bruce_file_id_t file = BRUCE_FILE_ID_INVALID;
    if (result == BRUCE_OK) {
        result = storage__open(out_path, BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE, &file);
    }
    if (result != BRUCE_OK) {
        memory__free(text);
        return result;
    }
    for (size_t i = 0; i < count && result == BRUCE_OK; ++i) {
        size_t length = rf_sub__format(bursts[i], text, RF_SUB_MAX);
        if (length == 0) {
            result = BRUCE_ERR_RESOURCE_LIMIT;
            break;
        }
        size_t written = 0;
        result = storage__write(file, text, length, &written);
        if (result == BRUCE_OK && written != length) result = BRUCE_ERR_IO;
    }
    bruce_result_t closed = storage__close(file);
    if (result == BRUCE_OK) result = closed;
    if (result != BRUCE_OK) (void)storage__remove(out_path); /* Not half a remote. */
    memory__free(text);
    return result;
}

bruce_result_t rf_sub__save(const bruce_rf_burst_t *burst, char *out_path, size_t path_size) {
    return rf_sub__save_many(&burst, 1, out_path, path_size);
}
