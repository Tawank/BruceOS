#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"
#include "core_sdk/storage.h"

#define RECORDER_TAKE__RATE 16000u /* Mono, 16-bit. */
#define RECORDER_TAKE__CHUNK 1024u

/* The last recording. It goes straight to the SD card when there is one.
 * Otherwise it stays in PSRAM until it is saved, since writing to the
 * internal flash stops the interrupts the microphone needs. Boards with
 * neither record to the internal flash all the same. */
typedef struct {
    size_t frames;
    size_t saved_frames; /* Progress of a save from memory. */
    bool saved;
    char path[BRUCE_STORAGE_PATH_MAX]; /* Of the file holding it, once there is one. */
    /* The rest belongs to recorder_take.c. */
    int16_t *memory;
    size_t capacity;
    bruce_file_id_t file;
    size_t chunk_frames;
    int16_t chunk[RECORDER_TAKE__CHUNK];
} recorder_take_t;

/* Drops the previous recording and starts a new one. */
bruce_result_t recorder_take__begin(recorder_take_t *take);
/* BRUCE_ERR_RESOURCE_LIMIT once the memory is full; what came before is kept. */
bruce_result_t recorder_take__append(recorder_take_t *take, const int16_t *samples, size_t frames);
bruce_result_t recorder_take__finish(recorder_take_t *take);
/* Returns the frames read, fewer at the end. */
size_t recorder_take__read(recorder_take_t *take, size_t position, int16_t *samples, size_t frames);
/* Does part of the saving: BRUCE_ERR_BUSY until it is done. */
bruce_result_t recorder_take__save(recorder_take_t *take);
/* Frees everything, and deletes a recording that was not saved. */
void recorder_take__discard(recorder_take_t *take);
