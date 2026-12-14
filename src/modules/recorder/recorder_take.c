#include "recorder_take.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/clock.h"
#include "core_sdk/memory.h"

#define RECORDER_TAKE__HEADER_BYTES 44u
#define RECORDER_TAKE__MOST_SECONDS 120u /* In memory only. */
#define RECORDER_TAKE__LEAST_SECONDS 5u
#define RECORDER_TAKE__KEEP_FREE 65536u /* Of the internal storage. */

static const char *const s_sd_folder = "/sdcard/recordings";
static const char *const s_folder = "/recordings";
static const char *const s_unsaved_name = "unsaved.wav";

static void recorder_take__close(recorder_take_t *take) {
    if (take->file != BRUCE_FILE_ID_INVALID) (void)storage__close(take->file);
    take->file = BRUCE_FILE_ID_INVALID;
}

static bruce_result_t recorder_take__write(recorder_take_t *take, const void *data, size_t size) {
    size_t written = 0;
    bruce_result_t result = storage__write(take->file, data, size, &written);
    return result == BRUCE_OK && written != size ? BRUCE_ERR_IO : result;
}

static void recorder_take__put(uint8_t *out, uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out[i] = (uint8_t)(value >> (8 * i));
}

static bruce_result_t recorder_take__write_header(recorder_take_t *take) {
    uint8_t header[RECORDER_TAKE__HEADER_BYTES];
    uint32_t bytes = (uint32_t)(take->frames * sizeof(int16_t));
    memcpy(header, "RIFF....WAVEfmt ", 16);
    recorder_take__put(header + 4, bytes + sizeof(header) - 8u, 4);
    recorder_take__put(header + 16, 16, 4);
    recorder_take__put(header + 20, 1, 2); /* PCM */
    recorder_take__put(header + 22, 1, 2); /* Mono */
    recorder_take__put(header + 24, RECORDER_TAKE__RATE, 4);
    recorder_take__put(header + 28, RECORDER_TAKE__RATE * sizeof(int16_t), 4);
    recorder_take__put(header + 32, sizeof(int16_t), 2);
    recorder_take__put(header + 34, 16, 2);
    memcpy(header + 36, "data", 4);
    recorder_take__put(header + 40, bytes, 4);
    return recorder_take__write(take, header, sizeof(header));
}

static bruce_result_t recorder_take__create(recorder_take_t *take) {
    bruce_result_t result = storage__open(
        take->path, BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE | BRUCE_STORAGE_OPEN_TRUNCATE, &take->file
    );
    return result == BRUCE_OK ? recorder_take__write_header(take) : result;
}

/* Takes at most half of the free PSRAM, and no more than can be saved. */
static bruce_result_t recorder_take__reserve(recorder_take_t *take, size_t psram_free_block) {
    size_t total = 0, used = 0;
    size_t bytes = psram_free_block / 2u;
    size_t most = RECORDER_TAKE__MOST_SECONDS * RECORDER_TAKE__RATE * sizeof(int16_t);
    if (bytes > most) bytes = most;
    if (storage__get_usage(s_folder, &total, &used) == BRUCE_OK) {
        size_t room = total > used + RECORDER_TAKE__KEEP_FREE ? total - used - RECORDER_TAKE__KEEP_FREE : 0;
        if (bytes > room) bytes = room;
    }
    if (bytes < RECORDER_TAKE__LEAST_SECONDS * RECORDER_TAKE__RATE * sizeof(int16_t)) return BRUCE_ERR_NO_MEMORY;
    take->memory = (int16_t *)memory__external_malloc_writable(bytes);
    if (take->memory == NULL) return BRUCE_ERR_NO_MEMORY;
    take->capacity = bytes / sizeof(int16_t);
    return BRUCE_OK;
}

bruce_result_t recorder_take__begin(recorder_take_t *take) {
    recorder_take__discard(take);
    const char *folder = s_sd_folder;
    if (storage__mkdir(folder) != BRUCE_OK) {
        bruce_memory_stats_t stats;
        if (memory__get_stats(&stats) == BRUCE_OK && stats.psram_total > 0)
            return recorder_take__reserve(take, stats.psram_largest_block);
        folder = s_folder;
        bruce_result_t result = storage__mkdir(folder);
        if (result != BRUCE_OK) return result;
    }
    snprintf(take->path, sizeof(take->path), "%s/%s", folder, s_unsaved_name);
    bruce_result_t result = recorder_take__create(take);
    if (result != BRUCE_OK) recorder_take__discard(take);
    return result;
}

static bruce_result_t recorder_take__flush(recorder_take_t *take) {
    bruce_result_t result = recorder_take__write(take, take->chunk, take->chunk_frames * sizeof(int16_t));
    if (result == BRUCE_OK) take->frames += take->chunk_frames;
    take->chunk_frames = 0;
    return result;
}

bruce_result_t recorder_take__append(recorder_take_t *take, const int16_t *samples, size_t frames) {
    if (take->memory != NULL) {
        size_t room = take->capacity - take->frames;
        size_t count = frames < room ? frames : room;
        memcpy(take->memory + take->frames, samples, count * sizeof(*samples));
        take->frames += count;
        return count < frames ? BRUCE_ERR_RESOURCE_LIMIT : BRUCE_OK;
    }
    while (frames > 0) {
        size_t count = RECORDER_TAKE__CHUNK - take->chunk_frames;
        if (count > frames) count = frames;
        memcpy(take->chunk + take->chunk_frames, samples, count * sizeof(*samples));
        take->chunk_frames += count;
        samples += count;
        frames -= count;
        if (take->chunk_frames < RECORDER_TAKE__CHUNK) break;
        bruce_result_t result = recorder_take__flush(take);
        if (result != BRUCE_OK) return result;
    }
    return BRUCE_OK;
}

bruce_result_t recorder_take__finish(recorder_take_t *take) {
    if (take->memory != NULL) return BRUCE_OK;
    bruce_result_t result = take->chunk_frames > 0 ? recorder_take__flush(take) : BRUCE_OK;
    /* The header again, now with the length, even if the card filled up. */
    bruce_result_t header = storage__seek(take->file, 0, SEEK_SET, NULL);
    if (header == BRUCE_OK) header = recorder_take__write_header(take);
    recorder_take__close(take);
    return result != BRUCE_OK ? result : header;
}

size_t recorder_take__read(recorder_take_t *take, size_t position, int16_t *samples, size_t frames) {
    if (position >= take->frames) return 0;
    if (frames > take->frames - position) frames = take->frames - position;
    if (take->memory != NULL) {
        memcpy(samples, take->memory + position, frames * sizeof(*samples));
        return frames;
    }
    if (take->file == BRUCE_FILE_ID_INVALID &&
        storage__open(take->path, BRUCE_STORAGE_OPEN_READ, &take->file) != BRUCE_OK) return 0;
    size_t size = 0;
    int64_t offset = RECORDER_TAKE__HEADER_BYTES + (int64_t)position * (int64_t)sizeof(*samples);
    if (storage__seek(take->file, offset, SEEK_SET, NULL) != BRUCE_OK ||
        storage__read(take->file, samples, frames * sizeof(*samples), &size) != BRUCE_OK) return 0;
    return size / sizeof(*samples);
}

/* Named after the time, if the clock is set, or numbered. */
static bruce_result_t recorder_take__new_path(const char *folder, char *out, size_t capacity) {
    char name[40] = "recording";
    bruce_clock_datetime_t now;
    if (clock__get_local(&now) == BRUCE_OK && now.year >= 2025) {
        snprintf(name, sizeof(name), "%04u-%02u-%02u_%02u-%02u-%02u", now.year, now.month, now.day, now.hour,
                 now.minute, now.second);
    }
    for (unsigned number = 1; number < 1000; ++number) {
        if (number == 1) snprintf(out, capacity, "%s/%s.wav", folder, name);
        else snprintf(out, capacity, "%s/%s_%u.wav", folder, name, number);
        bool exists = false;
        bruce_result_t result = storage__exists(out, &exists);
        if (result != BRUCE_OK || !exists) return result;
    }
    return BRUCE_ERR_ALREADY_EXISTS;
}

static bruce_result_t recorder_take__rename(recorder_take_t *take) {
    recorder_take__close(take);
    bool on_sd = strncmp(take->path, s_sd_folder, strlen(s_sd_folder)) == 0;
    char path[sizeof(take->path)];
    bruce_result_t result = recorder_take__new_path(on_sd ? s_sd_folder : s_folder, path, sizeof(path));
    if (result == BRUCE_OK) result = storage__rename(take->path, path);
    if (result != BRUCE_OK) return result;
    memcpy(take->path, path, sizeof(path));
    take->saved = true;
    return BRUCE_OK;
}

/* Copies the next piece of the memory to the file. */
static bruce_result_t recorder_take__store(recorder_take_t *take) {
    if (take->file == BRUCE_FILE_ID_INVALID) {
        take->saved_frames = 0;
        bruce_result_t result = storage__mkdir(s_folder);
        if (result == BRUCE_OK) result = recorder_take__new_path(s_folder, take->path, sizeof(take->path));
        if (result != BRUCE_OK) {
            take->path[0] = '\0';
            return result;
        }
        result = recorder_take__create(take);
        return result == BRUCE_OK ? BRUCE_ERR_BUSY : result;
    }
    size_t count = take->frames - take->saved_frames;
    if (count > 4u * RECORDER_TAKE__CHUNK) count = 4u * RECORDER_TAKE__CHUNK;
    bruce_result_t result =
        recorder_take__write(take, take->memory + take->saved_frames, count * sizeof(*take->memory));
    if (result != BRUCE_OK) return result;
    take->saved_frames += count;
    if (take->saved_frames < take->frames) return BRUCE_ERR_BUSY;
    recorder_take__close(take);
    take->saved = true;
    return BRUCE_OK;
}

bruce_result_t recorder_take__save(recorder_take_t *take) {
    if (take->memory == NULL) return recorder_take__rename(take);
    bruce_result_t result = recorder_take__store(take);
    if (result != BRUCE_OK && result != BRUCE_ERR_BUSY) {
        recorder_take__close(take);
        if (take->path[0] != '\0') (void)storage__remove(take->path);
        take->path[0] = '\0';
    }
    return result;
}

void recorder_take__discard(recorder_take_t *take) {
    recorder_take__close(take);
    if (!take->saved && take->path[0] != '\0') (void)storage__remove(take->path);
    if (take->memory != NULL) (void)memory__external_free(take->memory);
    memset(take, 0, sizeof(*take));
    take->file = BRUCE_FILE_ID_INVALID;
}
