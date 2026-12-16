#include "remote_file.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "core_sdk/memory.h"
#include "core_sdk/storage.h"

#define REMOTE_FILE_MAX (256u * 1024u)
#define REMOTE_RAW_PER_LINE 512 /* As rf_sub.c writes them. */
#define REMOTE_DEFAULT_KHZ 433920
#define REMOTE_DEFAULT_PRESET "FuriHalSubGhzPresetOok270Async"
#define REMOTE_SUB_FILETYPE "Bruce SubGhz File"
#define REMOTE_IR_FILETYPE "IR signals file"

remote_kind_t remote__kind_of(const char *path) {
    size_t length = strlen(path);
    return length > 3 && strcasecmp(path + length - 3, ".ir") == 0 ? REMOTE_KIND_IR : REMOTE_KIND_SUB;
}

/* ---- Reading ---- */

static bruce_result_t remote__read_all(const char *path, char **out_text) {
    bruce_file_id_t file = BRUCE_FILE_ID_INVALID;
    bruce_result_t result = storage__open(path, BRUCE_STORAGE_OPEN_READ, &file);
    if (result != BRUCE_OK) return result;
    uint64_t size = 0;
    result = storage__seek(file, 0, SEEK_END, &size);
    if (result == BRUCE_OK) result = storage__seek(file, 0, SEEK_SET, NULL);
    if (result == BRUCE_OK && size > REMOTE_FILE_MAX) result = BRUCE_ERR_RESOURCE_LIMIT;
    char *text = result == BRUCE_OK ? memory__malloc((size_t)size + 1) : NULL;
    if (result == BRUCE_OK && text == NULL) result = BRUCE_ERR_NO_MEMORY;
    size_t used = 0;
    while (result == BRUCE_OK && used < size) {
        size_t got = 0;
        result = storage__read(file, text + used, (size_t)size - used, &got);
        if (result == BRUCE_OK && got == 0) break;
        used += got;
    }
    (void)storage__close(file);
    if (result != BRUCE_OK) {
        memory__free(text);
        return result;
    }
    text[used] = '\0';
    *out_text = text;
    return BRUCE_OK;
}

static remote_button_t *remote__append(remote_t *remote) {
    if (remote->count == remote->capacity) {
        size_t capacity = remote->capacity == 0 ? 8 : remote->capacity * 2;
        remote_button_t *grown = memory__realloc(remote->signals, capacity * sizeof(*grown));
        if (grown == NULL) return NULL;
        remote->signals = grown;
        remote->capacity = capacity;
    }
    remote_button_t *signal = &remote->signals[remote->count++];
    memset(signal, 0, sizeof(*signal));
    return signal;
}

/* What a file's signals share until one says otherwise. */
typedef struct {
    remote_t *remote;
    size_t first;               /* The file's first signal: an added file's go after the others. */
    remote_button_t *signal; /* The one being read; NULL before the first. */
    uint32_t frequency_khz;
    char preset[REMOTE_PRESET_MAX];
    bool failed;
} remote_reader_t;

static remote_button_t *remote__begin(remote_reader_t *reader) {
    remote_button_t *signal = remote__append(reader->remote);
    if (signal == NULL) {
        reader->failed = true;
        return NULL;
    }
    signal->frequency_khz = reader->frequency_khz;
    snprintf(signal->preset, sizeof(signal->preset), "%s", reader->preset);
    reader->signal = signal;
    return signal;
}

/* The signal a line about it goes to: a new one when `fresh` (it would say
 * again what the one being read already has). */
static remote_button_t *remote__signal_for(remote_reader_t *reader, bool fresh) {
    remote_button_t *signal = reader->signal;
    if (signal == NULL || fresh || signal->protocol[0] != '\0') return remote__begin(reader);
    return signal;
}

static void remote__add_extra(remote_reader_t *reader, const char *key, const char *value) {
    remote_button_t *signal = reader->signal;
    if (signal == NULL) return; /* The header's, e.g. Filetype. */
    size_t used = signal->extra != NULL ? strlen(signal->extra) : 0;
    size_t add = strlen(key) + strlen(value) + 3;
    char *grown = memory__realloc(signal->extra, used + add + 1);
    if (grown == NULL) {
        reader->failed = true;
        return;
    }
    snprintf(grown + used, add + 1, "%s: %s\n", key, value);
    signal->extra = grown;
}

static void remote__add_raw(remote_reader_t *reader, const char *value) {
    remote_button_t *signal = reader->signal;
    if (signal == NULL) return;
    for (const char *at = value; *at != '\0';) {
        char *end = NULL;
        long us = strtol(at, &end, 10);
        if (end == at) break;
        at = end;
        if ((signal->count & 255u) == 0) {
            int32_t *grown = memory__realloc(signal->pulses, (signal->count + 256u) * sizeof(*grown));
            if (grown == NULL) {
                reader->failed = true;
                return;
            }
            signal->pulses = grown;
        }
        signal->pulses[signal->count++] = (int32_t)us;
    }
}

static uint64_t remote__hex(const char *value) {
    uint64_t key = 0;
    for (const char *at = value; *at != '\0'; ++at) {
        if (isxdigit((unsigned char)*at)) key = key << 4 | (uint64_t)(isdigit((unsigned char)*at) ? *at - '0' : (tolower((unsigned char)*at) - 'a' + 10));
    }
    return key;
}

/* An .ir line: "name:" starts a button, the rest is its record. */
static void remote__ir_line(remote_reader_t *reader, const char *key, const char *value) {
    remote_button_t *signal = reader->signal;
    if (strcasecmp(key, "name") == 0) {
        signal = remote__begin(reader);
        if (signal != NULL) snprintf(signal->name, sizeof(signal->name), "%s", value);
    } else if (signal != NULL && strcasecmp(key, "icon") == 0) {
        snprintf(signal->icon, sizeof(signal->icon), "%s", value);
    } else if (signal != NULL) {
        /* What it is, for the terminal's list. */
        if (strcasecmp(key, "protocol") == 0) snprintf(signal->protocol, sizeof(signal->protocol), "%s", value);
        if (strcasecmp(key, "type") == 0 && strcasecmp(value, "raw") == 0 && signal->protocol[0] == '\0') {
            snprintf(signal->protocol, sizeof(signal->protocol), "RAW");
        }
        remote__add_extra(reader, key, value);
    }
}

static void remote__line(remote_reader_t *reader, char *line) {
    char *colon = strchr(line, ':');
    if (line[0] == '#' || colon == NULL) return;
    *colon = '\0';
    char *key = line, *value = colon + 1;
    while (*value == ' ' || *value == '\t') value++;
    for (char *end = colon; end > key && (end[-1] == ' ' || end[-1] == '\t'); --end) end[-1] = '\0';
    remote_button_t *signal = reader->signal;
    if (strcasecmp(key, "Filetype") == 0) {
        /* The remote's own, not an added file's. */
        if (reader->first == 0) snprintf(reader->remote->filetype, sizeof(reader->remote->filetype), "%s", value);
        return;
    } else if (strcasecmp(key, "Version") == 0) {
        return;
    } else if (strcmp(key, "View") == 0) {
        reader->remote->grid = strcasecmp(value, "grid") == 0;
    } else if (reader->remote->kind == REMOTE_KIND_IR) {
        remote__ir_line(reader, key, value);
    } else if (strcmp(key, "Name") == 0) {
        signal = remote__signal_for(reader, signal != NULL && signal->name[0] != '\0');
        if (signal != NULL) snprintf(signal->name, sizeof(signal->name), "%s", value);
    } else if (strcmp(key, "Icon") == 0) {
        signal = remote__signal_for(reader, signal != NULL && signal->icon[0] != '\0');
        if (signal != NULL) snprintf(signal->icon, sizeof(signal->icon), "%s", value);
    } else if (strcmp(key, "Frequency") == 0) {
        reader->frequency_khz = (uint32_t)(strtoul(value, NULL, 10) / 1000u);
        signal = remote__signal_for(reader, false);
        if (signal != NULL) signal->frequency_khz = reader->frequency_khz;
    } else if (strcmp(key, "Preset") == 0) {
        snprintf(reader->preset, sizeof(reader->preset), "%s", value);
        signal = remote__signal_for(reader, false);
        if (signal != NULL) snprintf(signal->preset, sizeof(signal->preset), "%s", value);
    } else if (strcmp(key, "Protocol") == 0) {
        signal = remote__signal_for(reader, false);
        if (signal != NULL) snprintf(signal->protocol, sizeof(signal->protocol), "%s", value);
    } else if (signal != NULL && strcmp(key, "Bit") == 0) {
        signal->bits = (uint8_t)strtoul(value, NULL, 10);
    } else if (signal != NULL && strcmp(key, "Key") == 0) {
        signal->key = remote__hex(value);
        signal->has_key = true;
    } else if (signal != NULL && strcmp(key, "TE") == 0) {
        signal->te = (uint16_t)strtoul(value, NULL, 10);
    } else if (strcmp(key, "RAW_Data") == 0) {
        remote__add_raw(reader, value);
    } else {
        remote__add_extra(reader, key, value);
    }
}

static void remote__free_signal(remote_button_t *signal) {
    memory__free(signal->pulses);
    memory__free(signal->extra);
}

void remote__name_by_code(remote_button_t *signal, size_t number) {
    /* Cut to fit a name: a long protocol with a 64-bit key doesn't. */
    char text[REMOTE_PROTOCOL_MAX + 24];
    uint32_t high = (uint32_t)(signal->key >> 32), low = (uint32_t)signal->key;
    if (!signal->has_key) snprintf(text, sizeof(text), "%s %u", signal->protocol, (unsigned)number);
    else if (high != 0) snprintf(text, sizeof(text), "%s %lX%08lX", signal->protocol, (unsigned long)high, (unsigned long)low);
    else snprintf(text, sizeof(text), "%s %lX", signal->protocol, (unsigned long)low);
    snprintf(signal->name, sizeof(signal->name), "%.*s", (int)sizeof(signal->name) - 1, text);
}

/* Unnamed signals: the file's name when it holds only the one, else what
 * they send (remote__name_by_code()). */
static void remote__name_new(remote_t *remote, size_t first, const char *path) {
    for (size_t i = first; i < remote->count; ++i) {
        remote_button_t *signal = &remote->signals[i];
        if (signal->name[0] != '\0') continue;
        if (remote->count - first == 1) remote__title(path, signal->name, sizeof(signal->name));
        else remote__name_by_code(signal, i + 1);
    }
}

static bruce_result_t remote__read(remote_t *remote, const char *path) {
    char *text = NULL;
    bruce_result_t result = remote__read_all(path, &text);
    if (result != BRUCE_OK) return result;
    remote_reader_t reader = {.remote = remote, .first = remote->count, .frequency_khz = REMOTE_DEFAULT_KHZ};
    snprintf(reader.preset, sizeof(reader.preset), "%s", REMOTE_DEFAULT_PRESET);
    for (char *line = text; line != NULL && !reader.failed;) {
        char *next = strchr(line, '\n');
        if (next != NULL) *next++ = '\0';
        size_t length = strlen(line);
        if (length > 0 && line[length - 1] == '\r') line[length - 1] = '\0';
        remote__line(&reader, line);
        line = next;
    }
    memory__free(text);
    /* A signal without a protocol (a Name line alone), or an .ir name
     * without a record, isn't one. */
    for (size_t i = reader.first; i < remote->count;) {
        bool sendable = remote->kind == REMOTE_KIND_IR ? remote->signals[i].extra != NULL
                                                       : remote->signals[i].protocol[0] != '\0';
        if (sendable) {
            ++i;
            continue;
        }
        remote__free_signal(&remote->signals[i]);
        memmove(&remote->signals[i], &remote->signals[i + 1], (remote->count - i - 1) * sizeof(remote->signals[0]));
        remote->count--;
    }
    if (reader.failed) return BRUCE_ERR_NO_MEMORY;
    if (remote->count == reader.first) return BRUCE_ERR_INVALID_ARGUMENT;
    remote__name_new(remote, reader.first, path);
    return BRUCE_OK;
}

bruce_result_t remote__load(remote_t *remote, const char *path) {
    memset(remote, 0, sizeof(*remote));
    remote->kind = remote__kind_of(path);
    bruce_result_t result = remote__read(remote, path);
    if (result != BRUCE_OK) remote__free(remote);
    return result;
}

bruce_result_t remote__add_file(remote_t *remote, const char *path) {
    if (remote__kind_of(path) != remote->kind) return BRUCE_ERR_UNSUPPORTED;
    bool grid = remote->grid; /* The added file's View is its own. */
    size_t before = remote->count;
    bruce_result_t result = remote__read(remote, path);
    remote->grid = grid;
    if (remote->count != before) remote->changed = true;
    return result;
}

void remote__free(remote_t *remote) {
    for (size_t i = 0; i < remote->count; ++i) remote__free_signal(&remote->signals[i]);
    memory__free(remote->signals);
    memset(remote, 0, sizeof(*remote));
}

/* ---- Writing ---- */

typedef struct {
    bruce_file_id_t file;
    char buffer[512];
    size_t used;
    bruce_result_t result;
} remote_writer_t;

static void remote__flush(remote_writer_t *writer) {
    if (writer->result != BRUCE_OK || writer->used == 0) return;
    size_t written = 0;
    writer->result = storage__write(writer->file, writer->buffer, writer->used, &written);
    if (writer->result == BRUCE_OK && written != writer->used) writer->result = BRUCE_ERR_IO;
    writer->used = 0;
}

static void remote__put(remote_writer_t *writer, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void remote__put(remote_writer_t *writer, const char *format, ...) {
    char piece[160];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(piece, sizeof(piece), format, args);
    va_end(args);
    if (n < 0) return;
    size_t length = (size_t)n < sizeof(piece) ? (size_t)n : sizeof(piece) - 1;
    if (writer->used + length > sizeof(writer->buffer)) remote__flush(writer);
    memcpy(writer->buffer + writer->used, piece, length);
    writer->used += length;
}

/* Long text (the extra lines) straight through. */
static void remote__put_text(remote_writer_t *writer, const char *text) {
    remote__flush(writer);
    size_t length = strlen(text), written = 0;
    if (writer->result != BRUCE_OK || length == 0) return;
    writer->result = storage__write(writer->file, text, length, &written);
    if (writer->result == BRUCE_OK && written != length) writer->result = BRUCE_ERR_IO;
}

static void remote__put_ir(remote_writer_t *writer, const remote_button_t *signal) {
    remote__put(writer, "#\nname: %s\n", signal->name);
    if (signal->icon[0] != '\0') remote__put(writer, "icon: %s\n", signal->icon);
    if (signal->extra != NULL) remote__put_text(writer, signal->extra);
}

static void remote__put_signal(remote_writer_t *writer, const remote_button_t *signal) {
    remote__put(writer, "#\nName: %s\n", signal->name);
    if (signal->icon[0] != '\0') remote__put(writer, "Icon: %s\n", signal->icon);
    remote__put(writer, "Frequency: %lu\nPreset: %s\nProtocol: %s\n", (unsigned long)signal->frequency_khz * 1000ul,
                   signal->preset, signal->protocol);
    if (signal->has_key) {
        remote__put(writer, "Bit: %u\nKey:", signal->bits);
        for (int shift = 56; shift >= 0; shift -= 8) {
            remote__put(writer, " %02X", (unsigned)((signal->key >> shift) & 0xFF));
        }
        remote__put(writer, "\nTE: %u\n", signal->te);
    }
    for (size_t i = 0; i < signal->count; ++i) {
        if (i % REMOTE_RAW_PER_LINE == 0) remote__put(writer, "%sRAW_Data:", i > 0 ? "\n" : "");
        remote__put(writer, " %ld", (long)signal->pulses[i]);
    }
    if (signal->count > 0) remote__put(writer, "\n");
    if (signal->extra != NULL) remote__put_text(writer, signal->extra);
}

bruce_result_t remote__save(remote_t *remote, const char *path) {
    remote_writer_t *writer = memory__calloc(1, sizeof(*writer));
    if (writer == NULL) return BRUCE_ERR_NO_MEMORY;
    writer->result = storage__open(
        path, BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE | BRUCE_STORAGE_OPEN_TRUNCATE, &writer->file
    );
    if (writer->result == BRUCE_OK) {
        bool ir = remote->kind == REMOTE_KIND_IR;
        const char *filetype = remote->filetype[0] != '\0' ? remote->filetype
                               : ir                       ? REMOTE_IR_FILETYPE
                                                          : REMOTE_SUB_FILETYPE;
        remote__put(writer, "Filetype: %s\nVersion: 1\n", filetype);
        if (remote->grid) remote__put(writer, "View: grid\n");
        for (size_t i = 0; i < remote->count; ++i) {
            if (ir) remote__put_ir(writer, &remote->signals[i]);
            else remote__put_signal(writer, &remote->signals[i]);
        }
        remote__flush(writer);
        bruce_result_t closed = storage__close(writer->file);
        if (writer->result == BRUCE_OK) writer->result = closed;
    }
    bruce_result_t result = writer->result;
    memory__free(writer);
    if (result == BRUCE_OK) remote->changed = false;
    return result;
}

/* ---- Editing ---- */

bruce_result_t remote__reorder(remote_t *remote, const size_t *order) {
    if (remote->count == 0) return BRUCE_OK;
    remote_button_t *sorted = memory__malloc(remote->count * sizeof(*sorted));
    if (sorted == NULL) return BRUCE_ERR_NO_MEMORY;
    bool changed = false;
    for (size_t i = 0; i < remote->count; ++i) {
        sorted[i] = remote->signals[order[i]];
        changed = changed || order[i] != i;
    }
    memcpy(remote->signals, sorted, remote->count * sizeof(*sorted));
    memory__free(sorted);
    remote->changed = remote->changed || changed;
    return BRUCE_OK;
}

void remote__remove(remote_t *remote, size_t index) {
    if (index >= remote->count) return;
    remote__free_signal(&remote->signals[index]);
    memmove(&remote->signals[index], &remote->signals[index + 1],
            (remote->count - index - 1) * sizeof(remote->signals[0]));
    remote->count--;
    remote->changed = true;
}

const remote_button_t *remote__find(const remote_t *remote, const char *name_or_number) {
    for (size_t i = 0; i < remote->count; ++i) {
        if (strcasecmp(remote->signals[i].name, name_or_number) == 0) return &remote->signals[i];
    }
    char *end = NULL;
    unsigned long number = strtoul(name_or_number, &end, 10);
    if (end != name_or_number && *end == '\0' && number >= 1 && number <= remote->count) {
        return &remote->signals[number - 1];
    }
    return NULL;
}

void remote__title(const char *path, char *out, size_t size) {
    const char *slash = strrchr(path, '/');
    const char *name = slash != NULL ? slash + 1 : path;
    size_t length = strlen(name);
    if (length > 4 && strcasecmp(name + length - 4, ".sub") == 0) length -= 4;
    else if (length > 3 && strcasecmp(name + length - 3, ".ir") == 0) length -= 3;
    snprintf(out, size, "%.*s", (int)length, name);
}
