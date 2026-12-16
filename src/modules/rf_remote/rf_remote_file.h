#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

/*
 * A .sub file as a remote: one or more signals, each a button.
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
 */

#define RF_REMOTE_NAME_MAX 32
#define RF_REMOTE_ICON_MAX 32
#define RF_REMOTE_PRESET_MAX 48
#define RF_REMOTE_PROTOCOL_MAX 24

typedef struct {
    char name[RF_REMOTE_NAME_MAX];
    char icon[RF_REMOTE_ICON_MAX]; /* "" for the default. */
    uint32_t frequency_khz;
    char preset[RF_REMOTE_PRESET_MAX];
    char protocol[RF_REMOTE_PROTOCOL_MAX];
    bool has_key; /* Bit, Key and TE were given. */
    uint8_t bits;
    uint16_t te;
    uint64_t key;
    int32_t *pulses; /* RAW_Data, in us, on positive and off negative. */
    size_t count;
    char *extra; /* The lines Bruce doesn't use, each ending in '\n'; NULL when none. */
} rf_remote_signal_t;

typedef struct {
    rf_remote_signal_t *signals;
    size_t count;
    size_t capacity;
    bool grid;    /* "View: grid": buttons as tiles. */
    bool changed; /* Since loaded or saved. */
} rf_remote_t;

/* Reads `path`. BRUCE_ERR_INVALID_ARGUMENT when it holds no signal. */
bruce_result_t rf_remote__load(rf_remote_t *remote, const char *path);
bruce_result_t rf_remote__save(rf_remote_t *remote, const char *path);
void rf_remote__free(rf_remote_t *remote);

/* Adds `path`'s signals after the others. */
bruce_result_t rf_remote__add_file(rf_remote_t *remote, const char *path);
/* Puts the signals in `order`: their indices, each once, e.g. from dialog__reorder(). */
bruce_result_t rf_remote__reorder(rf_remote_t *remote, const size_t *order);
void rf_remote__remove(rf_remote_t *remote, size_t index);

/* Names `signal` after what it sends, e.g. "Princeton 4455CC", or after its
 * protocol and `number` when it has no key, e.g. "RAW 2". */
void rf_remote__name_by_code(rf_remote_signal_t *signal, size_t number);

/* By its name, else by its number from 1; NULL when neither. */
const rf_remote_signal_t *rf_remote__find(const rf_remote_t *remote, const char *name_or_number);

/* `path`'s file name without ".sub": the remote's name. */
void rf_remote__title(const char *path, char *out, size_t size);
