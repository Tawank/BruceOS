#include "browser_image_cache.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "browser_document.h"
#include "core_sdk/http.h"
#include "core_sdk/memory.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/notification.h"
#include "core_sdk/storage.h"

/* A failed fetch is retried once before it's cached as a failure. On a board with no PSRAM, an HTTPS image fetch competes with
 * everything else for internal RAM, and the specific failure this guards
 * against -- mbedTLS's per-request TLS buffer needing a contiguous ~16 KiB
 * block that internal-heap fragmentation doesn't currently have, even though
 * plenty of free bytes exist in smaller pieces -- is usually transient: the
 * fragmentation picture shifts constantly as other things allocate and free.
 * One retry a moment later costs little and recovers the common case. */
#define BROWSER_IMAGE_FETCH_ATTEMPTS 2
#define BROWSER_IMAGE_INTERNAL_MAX_BYTES (32u * 1024u)

typedef struct {
    char url[BROWSER_URL_MAX];
    bool valid;
    bool oversized; /* HTTP body exceeded the download limit. */
    bool failed;         /* Slot remembers a failed fetch rather than data. */
    uint64_t retry_at_ms; /* failed slots only: don't retry before this. */
    bruce_result_t failure;
    bruce_http_response_t response;
    image_bitmap_t bitmap; /* Borrowed canvas when gif is set, owned otherwise. */
    bruce_gif_t *gif;
    uint64_t next_frame;
    uint32_t delay_ms;
    bool visible;
    bool advanced;
    uint16_t bitmap_box_width;
    uint16_t bitmap_box_height;
    bruce_display_color_t bitmap_background;
    bruce_result_t bitmap_failure;
    bool bitmap_failed;
    uint32_t last_used;
} browser_image_cache_slot_t;

struct browser_image_cache {
    browser_image_cache_slot_t slots[BROWSER_IMAGE_CACHE_SLOTS];
    uint32_t clock;
    size_t max_bytes;
    /* The one image being fetched in the background, if any. */
    bruce_http_job_id_t job;
    char job_url[BROWSER_URL_MAX];
    int job_attempts;
};

bruce_result_t browser_image_cache__create(browser_image_cache_t **out_cache) {
    if (out_cache == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    browser_image_cache_t *cache = memory__malloc(sizeof(*cache));
    if (cache == NULL) return BRUCE_ERR_NO_MEMORY;
    memset(cache, 0, sizeof(*cache));
    bruce_memory_stats_t stats = {0};
    bool psram = memory__get_stats(&stats) == BRUCE_OK && stats.psram_total > 0;
    cache->max_bytes = psram ? BROWSER_IMAGE_PSRAM_MAX_BYTES
                             : stats.swap_total > 0 ? BROWSER_IMAGE_MAX_BYTES : BROWSER_IMAGE_INTERNAL_MAX_BYTES;
    *out_cache = cache;
    return BRUCE_OK;
}

static void browser_image_cache__release_bitmap(browser_image_cache_slot_t *slot) {
    if (slot->gif) {
        image__gif_close(slot->gif);
        slot->gif = NULL;
        slot->bitmap = (image_bitmap_t){0};
    } else {
        image__bitmap_release(&slot->bitmap);
    }
    slot->visible = slot->advanced = false;
    slot->next_frame = 0;
}

static void browser_image_cache__release_slot(browser_image_cache_slot_t *slot) {
    browser_image_cache__release_bitmap(slot);
    http__response_free(&slot->response);
    slot->valid = false;
}

void browser_image_cache__destroy(browser_image_cache_t *cache) {
    if (cache == NULL) return;
    http__request_cancel(cache->job);
    for (size_t i = 0; i < BROWSER_IMAGE_CACHE_SLOTS; ++i) {
        browser_image_cache__release_slot(&cache->slots[i]);
    }
    memory__free(cache);
}

static browser_image_cache_slot_t *browser_image_cache__find(browser_image_cache_t *cache, const char *url) {
    for (size_t i = 0; i < BROWSER_IMAGE_CACHE_SLOTS; ++i) {
        if (cache->slots[i].valid && strcmp(cache->slots[i].url, url) == 0) return &cache->slots[i];
    }
    return NULL;
}

static browser_image_cache_slot_t *browser_image_cache__slot_to_reuse(browser_image_cache_t *cache) {
    browser_image_cache_slot_t *oldest = &cache->slots[0];
    for (size_t i = 0; i < BROWSER_IMAGE_CACHE_SLOTS; ++i) {
        if (!cache->slots[i].valid) return &cache->slots[i];
        if (cache->slots[i].last_used < oldest->last_used) oldest = &cache->slots[i];
    }
    return oldest;
}

static bruce_result_t browser_image_cache__start_fetch(browser_image_cache_t *cache, const char *url) {
    bruce_http_request_t request = {
        .url = url,
        .method = "GET",
        .max_response_bytes = cache->max_bytes,
    };
    bruce_result_t result = http__request_start(&request, &cache->job);
    if (result == BRUCE_OK) cache->job_attempts++;
    return result;
}

/* Use one download's worth of space for all retained originals combined.
 * Retiring a slot also drops its fitted bitmap and any GIF state. */
static void browser_image_cache__make_room(browser_image_cache_t *cache, size_t incoming) {
    size_t retained = incoming;
    for (size_t i = 0; i < BROWSER_IMAGE_CACHE_SLOTS; ++i) {
        if (cache->slots[i].valid) retained += cache->slots[i].response.body_len;
    }
    while (retained > cache->max_bytes) {
        browser_image_cache_slot_t *oldest = NULL;
        for (size_t i = 0; i < BROWSER_IMAGE_CACHE_SLOTS; ++i) {
            browser_image_cache_slot_t *slot = &cache->slots[i];
            if (slot->valid && slot->response.body != NULL &&
                (oldest == NULL || slot->last_used < oldest->last_used)) oldest = slot;
        }
        if (oldest == NULL) break;
        retained -= oldest->response.body_len;
        browser_image_cache__release_slot(oldest);
    }
}

/* Stores a fetch outcome in `url`'s slot: the bytes, or a failure remembered
 * for BROWSER_IMAGE_FAIL_COOLDOWN_MS. */
static void browser_image_cache__store(
    browser_image_cache_t *cache, const char *url, bruce_result_t result, bruce_http_response_t *response
) {
    /* Reuse an expired failure record for this same URL if there is one, so a
     * URL that keeps failing doesn't churn through every other slot. */
    browser_image_cache_slot_t *slot = browser_image_cache__find(cache, url);
    if (slot == NULL) slot = browser_image_cache__slot_to_reuse(cache);
    if (slot->valid) browser_image_cache__release_slot(slot);
    if (result == BRUCE_OK) browser_image_cache__make_room(cache, response->body_len);
    snprintf(slot->url, sizeof(slot->url), "%s", url);
    slot->last_used = ++cache->clock;
    slot->valid = true;
    /* A start failure can also be RESOURCE_LIMIT (no free HTTP jobs).
     * Only a completed transfer can have exceeded the byte limit. */
    slot->oversized = response != NULL && result == BRUCE_ERR_RESOURCE_LIMIT;
    slot->failed = result != BRUCE_OK;
    slot->bitmap_failed = false;
    if (slot->failed) {
        slot->failure = result;
        slot->retry_at_ms = runtime__now() + BROWSER_IMAGE_FAIL_COOLDOWN_MS;
        slot->response = (bruce_http_response_t){0};
    } else {
        slot->response = *response;
    }
}

bool browser_image_cache__poll(browser_image_cache_t *cache, const char **out_url) {
    if (cache == NULL || cache->job == BRUCE_HTTP_JOB_ID_INVALID) return false;
    bruce_http_response_t response = {0};
    bruce_result_t result = http__request_poll(cache->job, &response);
    if (result == BRUCE_ERR_BUSY) return false;
    cache->job = BRUCE_HTTP_JOB_ID_INVALID;

    bool usable = response.status_code >= 200 && response.status_code < 300 && response.body != NULL;
    if (result == BRUCE_OK && !usable) {
        http__response_free(&response);
        result = BRUCE_ERR_IO;
    }
    if (result != BRUCE_OK && result != BRUCE_ERR_RESOURCE_LIMIT &&
        cache->job_attempts < BROWSER_IMAGE_FETCH_ATTEMPTS &&
        browser_image_cache__start_fetch(cache, cache->job_url) == BRUCE_OK) {
        return false;
    }
    browser_image_cache__store(cache, cache->job_url, result, &response);
    if (out_url != NULL) *out_url = cache->job_url;
    return true;
}

const char *browser_image_cache__error(browser_image_cache_t *cache, const char *url, bruce_result_t result) {
    browser_image_cache_slot_t *slot = browser_image_cache__find(cache, url);
    if (slot && slot->oversized) {
        if (cache->max_bytes == BROWSER_IMAGE_PSRAM_MAX_BYTES) return "Image exceeds 2 MiB download limit";
        if (cache->max_bytes == BROWSER_IMAGE_MAX_BYTES) return "Image exceeds 256 KiB download limit";
        return "Image exceeds 32 KiB download limit";
    }
    if (result == BRUCE_ERR_NO_MEMORY) return "Not enough memory to load image";
    if (slot && slot->bitmap_failed) {
        if (result == BRUCE_ERR_UNSUPPORTED) return "Unsupported image format or encoding";
        if (result == BRUCE_ERR_RESOURCE_LIMIT) return "Image dimensions too large";
        return "Could not decode image";
    }
    if (result == BRUCE_ERR_IO) return "Image download failed";
    return result__to_string(result);
}

bool browser_image_cache__loading(const browser_image_cache_t *cache) {
    return cache != NULL && cache->job != BRUCE_HTTP_JOB_ID_INVALID;
}

static bruce_result_t browser_image_cache__get_encoded(
    browser_image_cache_t *cache, const char *url, const void **out_data, size_t *out_len
) {
    if (cache == NULL || url == NULL || url[0] == '\0' || out_data == NULL || out_len == NULL)
        return BRUCE_ERR_INVALID_ARGUMENT;

    browser_image_cache_slot_t *slot = browser_image_cache__find(cache, url);
    if (slot != NULL && !slot->failed) {
        slot->last_used = ++cache->clock;
        *out_data = slot->response.body;
        *out_len = slot->response.body_len;
        return BRUCE_OK;
    }
    if (slot != NULL && slot->failed && runtime__now() < slot->retry_at_ms) {
        /* Still within the cooldown from the last attempt -- report the
         * same failure again without touching the network at all. */
        return slot->failure;
    }
    if (cache->job != BRUCE_HTTP_JOB_ID_INVALID) {
        if (strcmp(cache->job_url, url) == 0) return BRUCE_ERR_BUSY;
        http__request_cancel(cache->job); /* the user moved on to another image */
        cache->job = BRUCE_HTTP_JOB_ID_INVALID;
    }
    if (url != cache->job_url) snprintf(cache->job_url, sizeof(cache->job_url), "%s", url);
    cache->job_attempts = 0;
    bruce_result_t result = browser_image_cache__start_fetch(cache, url);
    if (result != BRUCE_OK) {
        browser_image_cache__store(cache, url, result, NULL);
        return result;
    }
    return BRUCE_ERR_BUSY;
}

bruce_result_t browser_image_cache__get(
    browser_image_cache_t *cache, const char *url, uint16_t box_width, uint16_t box_height,
    bruce_display_color_t background, const image_bitmap_t **out_bitmap
) {
    if (out_bitmap == NULL || box_width == 0 || box_height == 0) return BRUCE_ERR_INVALID_ARGUMENT;
    *out_bitmap = NULL;

    const void *data = NULL;
    size_t len = 0;
    bruce_result_t result = browser_image_cache__get_encoded(cache, url, &data, &len);
    if (result != BRUCE_OK) return result;
    browser_image_cache_slot_t *slot = browser_image_cache__find(cache, url);
    if (slot == NULL) return BRUCE_ERR_NOT_FOUND;
    bool same_fit = slot->bitmap_box_width == box_width && slot->bitmap_box_height == box_height &&
                    slot->bitmap_background == background;
    if (same_fit && slot->bitmap.pixels != NULL) {
        *out_bitmap = &slot->bitmap;
        return BRUCE_OK;
    }
    /* A later explicit Select may have enough memory to decode the same bytes. */
    if (same_fit && slot->bitmap_failed && slot->bitmap_failure != BRUCE_ERR_NO_MEMORY)
        return slot->bitmap_failure;

    browser_image_cache__release_bitmap(slot);
    slot->bitmap_box_width = box_width;
    slot->bitmap_box_height = box_height;
    slot->bitmap_background = background;
    slot->bitmap_failed = false;
    if (len >= 6 && (memcmp(data, "GIF87a", 6) == 0 || memcmp(data, "GIF89a", 6) == 0)) {
        result = image__gif_open_memory(data, len, box_width, box_height, background, &slot->gif);
        if (result == BRUCE_OK) result = image__gif_frame(slot->gif, &slot->bitmap, &slot->delay_ms);
    } else {
        bruce_image_draw_options_t options = {.center = false, .fit = true, .background = background};
        image_bitmap_t decoded = {0};
        result = image__get_bitmap_from_memory(data, len, &options, &decoded);
        if (result == BRUCE_OK) result = image__bitmap_resize(&decoded, box_width, box_height, &slot->bitmap);
        image__bitmap_release(&decoded);
    }
    if (result != BRUCE_OK) {
        slot->bitmap_failed = true;
        slot->bitmap_failure = result;
        return result;
    }
    *out_bitmap = &slot->bitmap;
    return BRUCE_OK;
}

void browser_image_cache__begin_frame(browser_image_cache_t *cache) {
    if (!cache) return;
    for (size_t i = 0; i < BROWSER_IMAGE_CACHE_SLOTS; ++i) cache->slots[i].visible = false;
}

void browser_image_cache__shown(browser_image_cache_t *cache, const image_bitmap_t *bitmap) {
    if (!cache || !bitmap || bitmap->format != BRUCE_IMAGE_FORMAT_GIF) return;
    for (size_t i = 0; i < BROWSER_IMAGE_CACHE_SLOTS; ++i) {
        browser_image_cache_slot_t *slot = &cache->slots[i];
        if (&slot->bitmap != bitmap || !slot->gif) continue;
        slot->visible = true;
        if (!slot->next_frame) {
            /* Match the viewer's zero-delay default and bound very fast GIFs. */
            uint32_t delay = slot->delay_ms ? slot->delay_ms : 100;
            slot->next_frame = runtime__now() + (delay < 20 ? 20 : delay);
        }
        return;
    }
}

uint32_t browser_image_cache__frame_wait(const browser_image_cache_t *cache) {
    uint64_t now = runtime__now();
    uint32_t wait = UINT32_MAX;
    for (size_t i = 0; i < BROWSER_IMAGE_CACHE_SLOTS; ++i) {
        const browser_image_cache_slot_t *slot = &cache->slots[i];
        if (!slot->visible || slot->next_frame == UINT64_MAX) continue;
        if (slot->next_frame <= now) return 0;
        uint64_t remaining = slot->next_frame - now;
        if (remaining < wait) wait = (uint32_t)remaining;
    }
    return wait;
}

bool browser_image_cache__animate(browser_image_cache_t *cache) {
    uint64_t now = runtime__now();
    bool redraw = false;
    for (size_t i = 0; i < BROWSER_IMAGE_CACHE_SLOTS; ++i) {
        browser_image_cache_slot_t *slot = &cache->slots[i];
        if (!slot->visible || slot->next_frame > now) continue;
        bool looped = false;
        bruce_result_t result = image__gif_increment(slot->gif, &looped);
        if (result == BRUCE_OK) result = image__gif_frame(slot->gif, &slot->bitmap, &slot->delay_ms);
        if (result != BRUCE_OK) {
            browser_image_cache__release_bitmap(slot);
            slot->bitmap_failed = true;
            slot->bitmap_failure = result;
            (void)notification__push(browser_image_cache__error(cache, slot->url, result), 4000);
        } else if (looped && !slot->advanced) {
            slot->next_frame = UINT64_MAX; /* Single-frame GIF. */
            continue;
        } else {
            slot->advanced = true;
            slot->next_frame = 0; /* Start the delay when this frame is drawn. */
        }
        redraw = true;
    }
    return redraw;
}

bruce_result_t browser_image_cache__peek(
    browser_image_cache_t *cache, const char *url, const image_bitmap_t **out_bitmap
) {
    if (cache == NULL || url == NULL || url[0] == '\0' || out_bitmap == NULL)
        return BRUCE_ERR_INVALID_ARGUMENT;
    *out_bitmap = NULL;

    browser_image_cache_slot_t *slot = browser_image_cache__find(cache, url);
    if (slot == NULL) return BRUCE_ERR_NOT_FOUND;
    if (slot->failed) {
        if (runtime__now() >= slot->retry_at_ms) return BRUCE_ERR_NOT_FOUND;
        slot->last_used = ++cache->clock;
        return slot->failure;
    }
    if (slot->bitmap.pixels == NULL) {
        return slot->bitmap_failed ? slot->bitmap_failure : BRUCE_ERR_NOT_FOUND;
    }
    slot->last_used = ++cache->clock;
    *out_bitmap = &slot->bitmap;
    return BRUCE_OK;
}

bruce_result_t browser_image_cache__raw(
    browser_image_cache_t *cache, const char *url, const void **out_data, size_t *out_len
) {
    if (cache == NULL || url == NULL || url[0] == '\0' || out_data == NULL || out_len == NULL)
        return BRUCE_ERR_INVALID_ARGUMENT;

    browser_image_cache_slot_t *slot = browser_image_cache__find(cache, url);
    if (slot == NULL || slot->failed || slot->response.body == NULL) return BRUCE_ERR_NOT_FOUND;

    *out_data = slot->response.body;
    *out_len = slot->response.body_len;
    return BRUCE_OK;
}

bruce_result_t browser_image_cache__save(browser_image_cache_t *cache, const char *url, const char *dest_path) {
    if (dest_path == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    const void *data = NULL;
    size_t len = 0;
    bruce_result_t result = browser_image_cache__raw(cache, url, &data, &len);
    if (result != BRUCE_OK) return result;

    bruce_file_id_t file = BRUCE_FILE_ID_INVALID;
    result = storage__open(
        dest_path, BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE | BRUCE_STORAGE_OPEN_TRUNCATE, &file
    );
    if (result != BRUCE_OK) return result;

    size_t written = 0;
    result = storage__write(file, data, len, &written);
    if (result == BRUCE_OK && written != len) result = BRUCE_ERR_IO;
    bruce_result_t close_result = storage__close(file);
    return result != BRUCE_OK ? result : close_result;
}
