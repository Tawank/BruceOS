/* Screen share: the browser's getDisplayMedia() capture, sent as JPEG frames
 * sized to the device's screen, shown full screen by "webui share".
 *
 * POST /screenshare/start  begins a share (after Back on the device).
 * POST /screenshare        one frame: only the screen's 16x16 tiles that
 *                          changed, packed side by side into one JPEG (an
 *                          atlas). "BSP2", then uint16 tile size (16), tile
 *                          count, atlas width in tiles, reserved; uint32 JPEG
 *                          length; a byte column and row per tile, in atlas
 *                          order; the JPEG. Little-endian. No tiles keep the
 *                          viewer open. Replies "WxH", the size to send.
 * POST /screenshare/stop   ends it; the viewer closes.
 *
 * The viewer owns all the memory: its picture buffer and two frame slots,
 * taken once when it opens. Requests, served by any HTTP worker process,
 * receive straight into a free slot and allocate nothing: Core frees a block
 * only from the process that allocated it, so a frame handed from a worker
 * to the viewer could never be freed. A frame waits for a free slot, so the
 * browser runs one frame ahead of the screen: the next travels while this
 * one is decoded and drawn.
 *
 * Every step is timed and logged as averages every WEBUI_SHARE_STATS_MS. */

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "core_sdk/app_runner.h"
#include "core_sdk/display.h"
#include "core_sdk/image.h"
#include "core_sdk/input.h"
#include "core_sdk/memory.h"
#include "core_sdk/runtime.h"
#include "core_sdk/wifi.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "webui_internal.h"

#define TAG "webui_share"

#define WEBUI_SHARE_SLOTS 2
#define WEBUI_SHARE_FRAME_MAX (96u * 1024u)
#define WEBUI_SHARE_IDLE_MS 5000u /* Without frames the viewer closes. */
#define WEBUI_SHARE_POLL_MS 10u   /* The viewer sees to the keys at least this often. */
#define WEBUI_SHARE_PACE_MS 300u  /* How long a request waits for a free slot. */
#define WEBUI_SHARE_STATS_MS 2000u
#define WEBUI_SHARE_TILE 16 /* A JPEG block at 4:2:0: tiles don't bleed into each other. */
#define WEBUI_SHARE_ATLAS_HEADER 16u

enum { WEBUI_SHARE_OFF, WEBUI_SHARE_STARTING, WEBUI_SHARE_VIEWING };

/* A slot: FREE -> FILLING (a request receives into it) -> READY -> SHOWING
 * (the viewer decodes it) -> FREE. CLOSED while the viewer isn't there. */
enum { SLOT_CLOSED, SLOT_FREE, SLOT_FILLING, SLOT_READY, SLOT_SHOWING };

static uint8_t *s_slot_data[WEBUI_SHARE_SLOTS];
static size_t s_slot_length[WEBUI_SHARE_SLOTS];
static unsigned s_slot_order[WEBUI_SHARE_SLOTS]; /* When it became READY: the newest is shown. */
static atomic_int s_slot_state[WEBUI_SHARE_SLOTS];
static atomic_uint s_order;

static atomic_int s_viewer = WEBUI_SHARE_OFF;
static atomic_bool s_dismissed; /* Back on the device: refuse frames until the next start. */
static atomic_bool s_stop;
static atomic_int s_width, s_height; /* The viewer's area; 0 until it runs. */

/* Wake-ups, made once and never deleted, so a request on another process can
 * always give one: a frame came (to the viewer), a slot freed (to a request). */
static SemaphoreHandle_t s_frame_came, s_slot_freed;

static void webui_share__signal(SemaphoreHandle_t semaphore) {
    if (semaphore != NULL) (void)xSemaphoreGive(semaphore);
}

/* ---- Timing ----------------------------------------------------------------- */

/* Sums over WEBUI_SHARE_STATS_MS, logged as averages. Requests add theirs
 * from the HTTP workers, the viewer the rest. */
static struct {
    /* Per frame request: the whole handler, then its parts. */
    atomic_ullong requests, handler_us, auth_us, slot_us, receive_us, reply_us, bytes;
    atomic_ullong arrivals, arrival_gap_us; /* Between one frame stored and the next. */
    /* Per frame shown. */
    atomic_ullong shown, decode_us, begin_us, copy_us, present_us, parts, area, full;
    atomic_ullong idle_us; /* The viewer waiting for a frame. */
    atomic_ullong dropped, replaced;
} s_stats;
static atomic_ullong s_last_arrival_us;
static unsigned s_screen_tiles; /* The viewer's, for the share of it a frame changed. */

static uint64_t webui_share__us(void) { return (uint64_t)esp_timer_get_time(); }

static void webui_share__add(atomic_ullong *sum, uint64_t value) { atomic_fetch_add(sum, value); }

static double webui_share__avg_ms(unsigned long long us, unsigned long long count) {
    return count > 0 ? (double)us / (double)count / 1000.0 : 0.0;
}

static void webui_share__reset_stats(void) {
    atomic_ullong *fields = (atomic_ullong *)&s_stats;
    for (size_t i = 0; i < sizeof(s_stats) / sizeof(atomic_ullong); ++i) atomic_store(&fields[i], 0);
    atomic_store(&s_last_arrival_us, 0);
}

/* One line every WEBUI_SHARE_STATS_MS, averages per frame, then reset. */
static void webui_share__log_stats(uint64_t *since_us) {
    uint64_t now = webui_share__us();
    uint64_t elapsed = now - *since_us;
    if (elapsed < WEBUI_SHARE_STATS_MS * 1000ull) return;
    *since_us = now;
#define TAKE(field) unsigned long long field = atomic_exchange(&s_stats.field, 0)
    TAKE(requests);
    TAKE(handler_us);
    TAKE(auth_us);
    TAKE(slot_us);
    TAKE(receive_us);
    TAKE(reply_us);
    TAKE(bytes);
    TAKE(arrivals);
    TAKE(arrival_gap_us);
    TAKE(shown);
    TAKE(decode_us);
    TAKE(begin_us);
    TAKE(copy_us);
    TAKE(present_us);
    TAKE(idle_us);
    TAKE(dropped);
    TAKE(replaced);
    TAKE(parts);
    TAKE(area);
    TAKE(full);
#undef TAKE
    ESP_LOGW(
        TAG,
        "%.1f fps | in: every %.1f ms, handler %.1f (auth %.1f, slot wait %.1f, receive %.1f, reply %.1f, "
        "%.1f KB) | "
        "show: decode %.1f, begin %.1f, copy %.1f, present %.1f, idle %.1f ms | %.1f tiles, %.0f%% of the "
        "screen, %llu full | dropped %llu, replaced %llu",
        (double)shown / ((double)elapsed / 1e6),
        webui_share__avg_ms(arrival_gap_us, arrivals),
        webui_share__avg_ms(handler_us, requests),
        webui_share__avg_ms(auth_us, requests),
        webui_share__avg_ms(slot_us, requests),
        webui_share__avg_ms(receive_us, requests),
        webui_share__avg_ms(reply_us, requests),
        requests > 0 ? (double)bytes / (double)requests / 1024.0 : 0.0,
        webui_share__avg_ms(decode_us, shown),
        webui_share__avg_ms(begin_us, shown),
        webui_share__avg_ms(copy_us, shown),
        webui_share__avg_ms(present_us, shown),
        webui_share__avg_ms(idle_us, shown),
        shown > 0 ? (double)parts / (double)shown : 0.0,
        shown > 0 && s_screen_tiles > 0 ? 100.0 * (double)area / (double)shown / (double)s_screen_tiles : 0.0,
        full,
        dropped,
        replaced
    );
}

/* ---- Requests ----------------------------------------------------------------- */

static bool webui_share__claim(int slot, int from, int to) {
    return atomic_compare_exchange_strong(&s_slot_state[slot], &from, to);
}

/* The size frames should have: the viewer's area, or the whole screen before it runs. */
static void webui_share__size(int *out_width, int *out_height) {
    *out_width = atomic_load(&s_width);
    *out_height = atomic_load(&s_height);
    if (*out_width > 0 && *out_height > 0) return;
    uint16_t width = 0, height = 0;
    size_t pixels = 0;
    (void)display__snapshot(NULL, 0, &width, &height, &pixels);
    *out_width = width;
    *out_height = height;
}

/* 200, or 202 for a frame dropped (no viewer yet, or no slot): the browser sends it again. */
static bruce_result_t webui_share__reply_size(bruce_http_server_request_t *request, int status) {
    int width, height;
    webui_share__size(&width, &height);
    char text[24];
    snprintf(text, sizeof(text), "%dx%d", width, height);
    return webui__reply_text(request, status, text);
}

/* Reads and drops the rest of the body: answering before it was read leaves
 * it on the connection, where the server takes it for the next request. */
static void webui_share__drain(bruce_http_server_request_t *request, size_t left) {
    char scrap[256];
    while (left > 0) {
        int count = http_server_request__recv(request, scrap, left < sizeof(scrap) ? left : sizeof(scrap));
        if (count <= 0) break;
        left -= (size_t)count;
    }
}

static bruce_result_t
webui_share__refuse(bruce_http_server_request_t *request, int status, const char *text) {
    webui_share__drain(request, http_server_request__content_length(request));
    return webui__reply_text(request, status, text);
}

bruce_result_t webui__share_start(bruce_http_server_request_t *request, void *context) {
    (void)context;
    bruce_result_t auth_response;
    if (!webui__require_auth(request, &auth_response)) return auth_response;
    atomic_store(&s_dismissed, false);
    atomic_store(&s_stop, false);
    return webui_share__reply_size(request, 200);
}

bruce_result_t webui__share_stop(bruce_http_server_request_t *request, void *context) {
    (void)context;
    bruce_result_t auth_response;
    if (!webui__require_auth(request, &auth_response)) return auth_response;
    atomic_store(&s_stop, true);
    webui_share__signal(s_frame_came);
    return webui__reply_text(request, 200, "Stopped");
}

/* A slot to receive into: a free one, waited for while the viewer shows one
 * and holds the next (the wait paces the browser, one frame ahead of the
 * screen); after WEBUI_SHARE_PACE_MS, one not shown yet, which a newer frame
 * replaces. -1 when none comes. */
static int webui_share__take_slot(void) {
    for (uint64_t since = runtime__now(); runtime__now() - since < WEBUI_SHARE_PACE_MS;) {
        for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) {
            if (webui_share__claim(i, SLOT_FREE, SLOT_FILLING)) return i;
        }
        if (atomic_load(&s_viewer) != WEBUI_SHARE_VIEWING) return -1;
        if (s_slot_freed != NULL) (void)xSemaphoreTake(s_slot_freed, 1);
    }
    for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) {
        if (webui_share__claim(i, SLOT_READY, SLOT_FILLING)) {
            atomic_fetch_add(&s_stats.replaced, 1);
            return i;
        }
    }
    return -1;
}

bruce_result_t webui__share_frame(bruce_http_server_request_t *request, void *context) {
    (void)context;
    uint64_t started = webui_share__us();
    bruce_result_t auth_response;
    if (!webui__require_auth(request, &auth_response)) return auth_response;
    uint64_t authenticated = webui_share__us();
    if (atomic_load(&s_dismissed)) return webui_share__refuse(request, 410, "Closed on the device");
    size_t length = http_server_request__content_length(request);
    if (length == 0 || length > WEBUI_SHARE_FRAME_MAX)
        return webui_share__refuse(request, 413, "Frame too large");
    atomic_store(&s_stop, false);
    /* No viewer yet: this frame opens it and is dropped; the next ones show. */
    int off = WEBUI_SHARE_OFF;
    if (atomic_compare_exchange_strong(&s_viewer, &off, WEBUI_SHARE_STARTING)) {
        if (app_runner__run_command("GUI=1 webui share", BRUCE_LAUNCH_FOREGROUND) < 0) {
            atomic_store(&s_viewer, WEBUI_SHARE_OFF);
            return webui_share__refuse(request, 503, "Could not open the viewer");
        }
    }
    int slot = atomic_load(&s_viewer) == WEBUI_SHARE_VIEWING ? webui_share__take_slot() : -1;
    if (slot < 0) {
        atomic_fetch_add(&s_stats.dropped, 1);
        webui_share__drain(request, length);
        return webui_share__reply_size(request, 202);
    }
    uint64_t slotted = webui_share__us();
    for (size_t received = 0; received < length;) {
        int count = http_server_request__recv(request, s_slot_data[slot] + received, length - received);
        if (count <= 0) {
            atomic_store(&s_slot_state[slot], SLOT_FREE);
            webui_share__signal(s_slot_freed);
            return webui__reply_text(request, 400, "Frame cut short");
        }
        received += (size_t)count;
    }
    uint64_t received_at = webui_share__us();
    /* Answered first, then handed over: woken, the viewer started decoding
     * between the reply's header and body writes and held the body for the
     * whole decode (measured: a 7-byte reply took ~30-40 ms). The next frame
     * travels while this one is decoded. */
    bruce_result_t result = webui_share__reply_size(request, 200);
    uint64_t replied = webui_share__us();
    s_slot_length[slot] = length;
    s_slot_order[slot] = atomic_fetch_add(&s_order, 1u);
    atomic_store(&s_slot_state[slot], SLOT_READY);
    webui_share__signal(s_frame_came);
    uint64_t last = atomic_exchange(&s_last_arrival_us, received_at);
    if (last != 0) {
        webui_share__add(&s_stats.arrival_gap_us, received_at - last);
        atomic_fetch_add(&s_stats.arrivals, 1);
    }
    webui_share__add(&s_stats.reply_us, replied - received_at);
    webui_share__add(&s_stats.handler_us, webui_share__us() - started);
    webui_share__add(&s_stats.auth_us, authenticated - started);
    webui_share__add(&s_stats.slot_us, slotted - authenticated);
    webui_share__add(&s_stats.receive_us, received_at - slotted);
    webui_share__add(&s_stats.bytes, length);
    atomic_fetch_add(&s_stats.requests, 1);
    return result;
}

/* ---- The viewer ----------------------------------------------------------------- */

static void webui_share__waiting(void) {
    if (display__begin_frame() != BRUCE_OK) return;
    (void)display__fill_screen(0x0000);
    int16_t char_w = 6, char_h = 8;
    (void)display__get_font_metrics(&char_w, &char_h);
    static const char *const lines[] = {"Screen share", "Waiting for the browser..."};
    (void)display__set_text_size(1);
    (void)display__set_text_color(0xFFFF);
    (void)display__set_text_bg_color(0x0000);
    for (int i = 0; i < 2; ++i) {
        int width = (int)strlen(lines[i]) * char_w;
        (void)display__set_cursor(
            (int16_t)((display__width() - width) / 2),
            (int16_t)(display__height() / 2 + (i - 1) * (char_h + 4))
        );
        (void)display__print(lines[i]);
    }
    (void)display__present();
}

static uint16_t webui_share__u16(const uint8_t *data) { return (uint16_t)(data[0] | data[1] << 8); }

static uint32_t webui_share__u32(const uint8_t *data) {
    return (uint32_t)data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

/* Decodes a frame's atlas into `scratch` and copies each tile into
 * `picture`, the whole screen as last shown. Returns the tiles placed, and
 * the rows they span in *top / *bottom; -1 for a frame that isn't one. */
static int webui_share__decode_tiles(
    int slot, uint16_t *picture, uint16_t *scratch, size_t scratch_pixels, int width, int height, int *top,
    int *bottom
) {
    const uint8_t *data = s_slot_data[slot];
    size_t length = s_slot_length[slot];
    if (length < WEBUI_SHARE_ATLAS_HEADER || memcmp(data, "BSP2", 4) != 0) return -1;
    unsigned tile = webui_share__u16(data + 4);
    unsigned count = webui_share__u16(data + 6);
    unsigned atlas_columns = webui_share__u16(data + 8);
    uint32_t jpeg_length = webui_share__u32(data + 12);
    if (count == 0) return 0; /* A keep-alive. */
    if (tile != WEBUI_SHARE_TILE || atlas_columns == 0 || atlas_columns > count) return -1;
    size_t positions = WEBUI_SHARE_ATLAS_HEADER;
    size_t jpeg_at = positions + 2u * count;
    if (jpeg_at > length || jpeg_length > length - jpeg_at) return -1;
    unsigned atlas_rows = (count + atlas_columns - 1) / atlas_columns;
    unsigned atlas_width = atlas_columns * tile, atlas_height = atlas_rows * tile;
    if ((size_t)atlas_width * atlas_height > scratch_pixels || atlas_width > UINT16_MAX ||
        atlas_height > UINT16_MAX)
        return -1;
    uint16_t w = 0, h = 0;
    if (image__decode_jpeg_into(
            data + jpeg_at, jpeg_length, scratch, (uint16_t)atlas_width, (uint16_t)atlas_height, &w, &h
        ) != BRUCE_OK ||
        w != atlas_width || h != atlas_height)
        return -1;
    int placed = 0;
    for (unsigned i = 0; i < count; ++i) {
        int x = data[positions + 2u * i] * (int)tile, y = data[positions + 2u * i + 1] * (int)tile;
        if (x >= width || y >= height) continue;
        int tile_w = width - x < (int)tile ? width - x : (int)tile;
        int tile_h = height - y < (int)tile ? height - y : (int)tile;
        const uint16_t *source =
            scratch + (size_t)(i / atlas_columns) * tile * atlas_width + (i % atlas_columns) * tile;
        for (int row = 0; row < tile_h; ++row) {
            memcpy(
                picture + (size_t)(y + row) * width + x,
                source + (size_t)row * atlas_width,
                (size_t)tile_w * sizeof(uint16_t)
            );
        }
        if (y < *top) *top = y;
        if (y + tile_h > *bottom) *bottom = y + tile_h;
        placed++;
    }
    return placed;
}

/* Shows a frame: the rows its tiles span, copied from the picture as one
 * block and sent as one full-width band; or the whole picture when the
 * screen needs it all (first frame, or the viewer was covered). */
static void webui_share__show(
    int slot, uint16_t *picture, uint16_t *scratch, size_t scratch_pixels, int width, int height, bool *full
) {
    int top = height, bottom = 0;
    uint64_t started = webui_share__us();
    int tiles =
        webui_share__decode_tiles(slot, picture, scratch, scratch_pixels, width, height, &top, &bottom);
    uint64_t decoded_at = webui_share__us();
    /* The slot is free once decoded: the next frame can come in while this one is drawn. */
    atomic_store(&s_slot_state[slot], SLOT_FREE);
    webui_share__signal(s_slot_freed);
    if (display__viewport_changed()) *full = true;
    if (tiles <= 0 && !*full) return; /* Nothing changed (a keep-alive), or not a frame. */
    if (*full) {
        top = 0;
        bottom = height;
    }
    if (display__begin_frame() != BRUCE_OK) {
        *full = true; /* Not shown: the next one redraws everything. */
        return;
    }
    uint64_t begun = webui_share__us();
    (void)display__draw_rgb_bitmap(
        0, (int16_t)top, picture + (size_t)top * width, (int16_t)width, (int16_t)(bottom - top)
    );
    uint64_t copied = webui_share__us();
    (void)display__present_rect(0, (int16_t)top, (int16_t)width, (int16_t)(bottom - top));
    uint64_t presented = webui_share__us();
    if (*full) atomic_fetch_add(&s_stats.full, 1);
    *full = false;
    webui_share__add(&s_stats.decode_us, decoded_at - started);
    webui_share__add(&s_stats.begin_us, begun - decoded_at);
    webui_share__add(&s_stats.copy_us, copied - begun);
    webui_share__add(&s_stats.present_us, presented - copied);
    webui_share__add(&s_stats.parts, (uint64_t)(tiles > 0 ? tiles : 0));
    webui_share__add(&s_stats.area, (uint64_t)(tiles > 0 ? tiles : 0));
    atomic_fetch_add(&s_stats.shown, 1);
}

/* The newest READY slot, now SHOWING; an older READY one is dropped. -1 for none. */
static int webui_share__next(void) {
    int newest = -1;
    for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) {
        if (atomic_load(&s_slot_state[i]) != SLOT_READY) continue;
        if (newest < 0 || (int)(s_slot_order[i] - s_slot_order[newest]) > 0) newest = i;
    }
    if (newest < 0 || !webui_share__claim(newest, SLOT_READY, SLOT_SHOWING)) return -1;
    for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) {
        if (i != newest && webui_share__claim(i, SLOT_READY, SLOT_FREE)) webui_share__signal(s_slot_freed);
    }
    return newest;
}

/* Closes every slot, waiting out one a request is still receiving into,
 * so none is written after its memory goes. */
static void webui_share__close_slots(void) {
    for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) {
        /* Longer than a stalled receive can take (the server's 5 s timeout). */
        for (uint64_t since = runtime__now(); runtime__now() - since < 6000u;) {
            if (webui_share__claim(i, SLOT_FREE, SLOT_CLOSED) ||
                webui_share__claim(i, SLOT_READY, SLOT_CLOSED) ||
                webui_share__claim(i, SLOT_SHOWING, SLOT_CLOSED) ||
                atomic_load(&s_slot_state[i]) == SLOT_CLOSED)
                break;
            (void)runtime__delay(5);
        }
        atomic_store(&s_slot_state[i], SLOT_CLOSED);
        memory__free(s_slot_data[i]);
        s_slot_data[i] = NULL;
    }
}

/* "webui share": the viewer, until Back, the browser stops, or frames stop coming. */
int webui_share__view(void) {
    if (s_frame_came == NULL) {
        static StaticSemaphore_t storage[2];
        s_slot_freed = xSemaphoreCreateBinaryStatic(&storage[1]);
        s_frame_came = xSemaphoreCreateBinaryStatic(&storage[0]);
    }
    int width = display__width(), height = display__height();
    size_t screen_bytes = (size_t)width * height * sizeof(uint16_t);
    /* An atlas holds at most every tile: the screen rounded up to whole tiles. */
    unsigned columns = (unsigned)(width + WEBUI_SHARE_TILE - 1) / WEBUI_SHARE_TILE;
    unsigned rows = (unsigned)(height + WEBUI_SHARE_TILE - 1) / WEBUI_SHARE_TILE;
    size_t scratch_pixels = (size_t)columns * rows * WEBUI_SHARE_TILE * WEBUI_SHARE_TILE;
    /* The whole screen as last shown, drawn from; and where a frame's atlas decodes. */
    uint16_t *picture = width > 0 && height > 0 ? memory__malloc(screen_bytes) : NULL;
    uint16_t *scratch = width > 0 && height > 0 ? memory__malloc(scratch_pixels * sizeof(uint16_t)) : NULL;
    bool ok = picture != NULL && scratch != NULL;
    for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) {
        s_slot_data[i] = memory__malloc(WEBUI_SHARE_FRAME_MAX);
        ok = ok && s_slot_data[i] != NULL;
    }
    if (!ok) {
        for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) {
            memory__free(s_slot_data[i]);
            s_slot_data[i] = NULL;
        }
        memory__free(picture);
        memory__free(scratch);
        atomic_store(&s_viewer, WEBUI_SHARE_OFF);
        return BRUCE_ERR_NO_MEMORY;
    }
    memset(picture, 0, screen_bytes);
    s_screen_tiles = columns * rows;
    bool full = true;
    for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) atomic_store(&s_slot_state[i], SLOT_FREE);
    atomic_store(&s_width, width);
    atomic_store(&s_height, height);
    webui_share__reset_stats();
    /* Frames come one after another: the radio sleeping between beacons
     * added ~55 ms to every request. */
    (void)wifi__hold_awake(true);
    atomic_store(&s_viewer, WEBUI_SHARE_VIEWING);
    webui_share__waiting();
    uint64_t last_frame = runtime__now();
    uint64_t stats_since = webui_share__us();
    while (!atomic_load(&s_stop) && runtime__now() - last_frame < WEBUI_SHARE_IDLE_MS) {
        webui_share__log_stats(&stats_since);
        int slot = webui_share__next();
        if (slot >= 0) {
            webui_share__show(slot, picture, scratch, scratch_pixels, width, height, &full);
            last_frame = runtime__now();
        } else {
            /* Until a frame comes (or a tick, to see to the keys). */
            uint64_t waited = webui_share__us();
            (void)xSemaphoreTake(s_frame_came, pdMS_TO_TICKS(WEBUI_SHARE_POLL_MS));
            webui_share__add(&s_stats.idle_us, webui_share__us() - waited);
        }
        bruce_input_event_t event;
        bruce_result_t input = input__poll(&event);
        if (input == BRUCE_ERR_NOT_FOREGROUND) { /* Behind a menu: all of it again once back. */
            full = true;
            (void)runtime__delay(WEBUI_SHARE_POLL_MS);
        }
        if (input == BRUCE_OK && event.action == BRUCE_INPUT_PRESS && event.code == BRUCE_INPUT_CODE_BACK) {
            atomic_store(&s_dismissed, true);
            break;
        }
    }
    atomic_store(&s_viewer, WEBUI_SHARE_OFF);
    (void)wifi__hold_awake(false);
    webui_share__signal(s_slot_freed); /* A request waiting for a slot sees the viewer gone. */
    webui_share__close_slots();
    memory__free(picture);
    memory__free(scratch);
    atomic_store(&s_width, 0);
    atomic_store(&s_height, 0);
    return BRUCE_OK;
}
