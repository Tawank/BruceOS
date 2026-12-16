#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

/*
 * A .sub or .ir file as a remote: one or more signals, each a button.
 *
 * A Flipper or Bruce .sub file holds one signal. A remote holds several,
 * each starting at its own "Name:" (or a new "Protocol:"), with what isn't
 * said again (Frequency, Preset) kept from the one before:
 *
 *     Filetype: Bruce SubGhz File
 *     Version: 1
 *     View: grid
 *     #
 *     Name: Gate
 *     Icon: garage
 *     Frequency: 433920000
 *     Preset: FuriHalSubGhzPresetOok270Async
 *     Protocol: Princeton
 *     Bit: 24
 *     Key: 00 00 00 00 00 95 D5 D4
 *     TE: 350
 *
 * Lines Bruce doesn't use (a KeeLoq's Manufacture, a BinRAW's Data_RAW)
 * are kept with their signal, so saving doesn't lose them.
 *
 * A Flipper or Bruce .ir file already holds several, each from its "name:"
 * line, with "icon:" added the same way. Its other lines are kept as they
 * are, in `extra`: ir__transmit_record() sends them.
 *
 *     Filetype: IR signals file
 *     Version: 1
 *     #
 *     name: Power
 *     icon: power
 *     type: parsed
 *     protocol: NEC
 *     address: 07 00 00 00
 *     command: 02 00 00 00
 */

typedef enum {
    REMOTE_KIND_SUB, /* Sub-GHz: sent by an RF module. */
    REMOTE_KIND_IR,  /* Infrared. */
} remote_kind_t;

#define REMOTE_NAME_MAX 32
#define REMOTE_ICON_MAX 32
#define REMOTE_PRESET_MAX 48
#define REMOTE_PROTOCOL_MAX 24

typedef struct {
    char name[REMOTE_NAME_MAX];
    char icon[REMOTE_ICON_MAX]; /* "" for the default. */
    uint32_t frequency_khz;
    char preset[REMOTE_PRESET_MAX];
    char protocol[REMOTE_PROTOCOL_MAX];
    bool has_key; /* Bit, Key and TE were given. */
    uint8_t bits;
    uint16_t te;
    uint64_t key;
    int32_t *pulses; /* RAW_Data, in us, on positive and off negative. */
    size_t count;
    /* .sub: the lines Bruce doesn't use. .ir: all but name and icon, the
     * record sent. Each ends in '\n'; NULL when none. */
    char *extra;
} remote_button_t;

#define REMOTE_FILETYPE_MAX 40

typedef struct {
    remote_kind_t kind;
    char filetype[REMOTE_FILETYPE_MAX]; /* Its "Filetype:", written back as it was. */
    remote_button_t *signals;
    size_t count;
    size_t capacity;
    bool grid;    /* "View: grid": buttons as tiles. */
    bool changed; /* Since loaded or saved. */
} remote_t;

/* Reads `path`. BRUCE_ERR_INVALID_ARGUMENT when it holds no signal. */
bruce_result_t remote__load(remote_t *remote, const char *path);
bruce_result_t remote__save(remote_t *remote, const char *path);
void remote__free(remote_t *remote);

/* By its name's ending: ".ir" is infrared, anything else Sub-GHz. */
remote_kind_t remote__kind_of(const char *path);

/* Adds `path`'s signals after the others. BRUCE_ERR_UNSUPPORTED when it's
 * of the other kind. */
bruce_result_t remote__add_file(remote_t *remote, const char *path);
/* Puts the signals in `order`: their indices, each once, e.g. from dialog__reorder(). */
bruce_result_t remote__reorder(remote_t *remote, const size_t *order);
void remote__remove(remote_t *remote, size_t index);

/* Names `signal` after what it sends, e.g. "Princeton 4455CC", or after its
 * protocol and `number` when it has no key, e.g. "RAW 2". */
void remote__name_by_code(remote_button_t *signal, size_t number);

/* By its name, else by its number from 1; NULL when neither. */
const remote_button_t *remote__find(const remote_t *remote, const char *name_or_number);

/* `path`'s file name without ".sub" or ".ir": the remote's name. */
void remote__title(const char *path, char *out, size_t size);
