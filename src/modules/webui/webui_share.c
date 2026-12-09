/* Screen share: the browser's getDisplayMedia() capture, sent as JPEG frames
 * sized to the device's screen, shown full screen by "webui share".
 *
 * POST /screenshare/start  begins a share (after Back on the device).
 * POST /screenshare        one JPEG frame; replies "WxH", the size to send.
 *                          The first starts the viewer. 410 once the viewer
 *                          was dismissed with Back: the browser stops.
 * POST /screenshare/stop   ends it; the viewer closes.
 *
 * The viewer owns all the memory: its screen buffer and two frame slots,
 * taken once when it opens. Requests, served by any HTTP worker process,
 * receive straight into a free slot and allocate nothing: Core frees a block
 * only from the process that allocated it, so a frame handed from a worker
 * to the viewer could never be freed. Each reply waits for the frame to be
 * taken, so the browser goes at the screen's pace. */

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "core_sdk/app_runner.h"
#include "core_sdk/display.h"
#include "core_sdk/image.h"
#include "core_sdk/input.h"
#include "core_sdk/memory.h"
#include "core_sdk/runtime.h"
#include "webui_internal.h"

#define WEBUI_SHARE_SLOTS 2
#define WEBUI_SHARE_FRAME_MAX (96u * 1024u)
#define WEBUI_SHARE_IDLE_MS 5000u /* Without frames the viewer closes. */
#define WEBUI_SHARE_POLL_MS 10u
#define WEBUI_SHARE_PACE_MS 300u /* How long a request waits for a slot, and for its frame to be taken. */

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

static bruce_result_t webui_share__reply_size(bruce_http_server_request_t *request) {
    int width, height;
    webui_share__size(&width, &height);
    char text[24];
    snprintf(text, sizeof(text), "%dx%d", width, height);
    return webui__reply_text(request, 200, text);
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
    return webui_share__reply_size(request);
}

bruce_result_t webui__share_stop(bruce_http_server_request_t *request, void *context) {
    (void)context;
    bruce_result_t auth_response;
    if (!webui__require_auth(request, &auth_response)) return auth_response;
    atomic_store(&s_stop, true);
    return webui__reply_text(request, 200, "Stopped");
}

/* A slot to receive into: a free one, else one not shown yet (a newer frame
 * replaces it), waiting a little for the viewer. -1 when none comes. */
static int webui_share__take_slot(void) {
    for (uint64_t since = runtime__now(); runtime__now() - since < WEBUI_SHARE_PACE_MS;) {
        for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) {
            if (webui_share__claim(i, SLOT_FREE, SLOT_FILLING)) return i;
        }
        for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) {
            if (webui_share__claim(i, SLOT_READY, SLOT_FILLING)) return i;
        }
        if (atomic_load(&s_viewer) != WEBUI_SHARE_VIEWING) return -1;
        (void)runtime__delay(5);
    }
    return -1;
}

bruce_result_t webui__share_frame(bruce_http_server_request_t *request, void *context) {
    (void)context;
    bruce_result_t auth_response;
    if (!webui__require_auth(request, &auth_response)) return auth_response;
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
        webui_share__drain(request, length);
        return webui_share__reply_size(request);
    }
    for (size_t received = 0; received < length;) {
        int count = http_server_request__recv(request, s_slot_data[slot] + received, length - received);
        if (count <= 0) {
            atomic_store(&s_slot_state[slot], SLOT_FREE);
            return webui__reply_text(request, 400, "Frame cut short");
        }
        received += (size_t)count;
    }
    s_slot_length[slot] = length;
    s_slot_order[slot] = atomic_fetch_add(&s_order, 1u);
    atomic_store(&s_slot_state[slot], SLOT_READY);
    /* Answered once the viewer took it: the browser goes at the screen's pace. */
    for (uint64_t since = runtime__now();
         atomic_load(&s_slot_state[slot]) == SLOT_READY && runtime__now() - since < WEBUI_SHARE_PACE_MS;) {
        (void)runtime__delay(5);
    }
    return webui_share__reply_size(request);
}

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

/* Decodes a frame into `pixels` (the viewer's size) and shows it centred. */
static void webui_share__show(int slot, uint16_t *pixels, int width, int height) {
    uint16_t w = 0, h = 0;
    if (image__decode_jpeg_into(
            s_slot_data[slot], s_slot_length[slot], pixels, (uint16_t)width, (uint16_t)height, &w, &h
        ) != BRUCE_OK)
        return;
    if (display__begin_frame() != BRUCE_OK) return;
    if (w < width || h < height) (void)display__fill_screen(0x0000);
    (void)display__draw_rgb_bitmap(
        (int16_t)((width - w) / 2), (int16_t)((height - h) / 2), pixels, (int16_t)w, (int16_t)h
    );
    (void)display__present();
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
        if (i != newest) (void)webui_share__claim(i, SLOT_READY, SLOT_FREE);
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
    int width = display__width(), height = display__height();
    uint16_t *pixels =
        width > 0 && height > 0 ? memory__malloc((size_t)width * height * sizeof(uint16_t)) : NULL;
    bool ok = pixels != NULL;
    for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) {
        s_slot_data[i] = memory__malloc(WEBUI_SHARE_FRAME_MAX);
        ok = ok && s_slot_data[i] != NULL;
    }
    if (!ok) {
        for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) {
            memory__free(s_slot_data[i]);
            s_slot_data[i] = NULL;
        }
        memory__free(pixels);
        atomic_store(&s_viewer, WEBUI_SHARE_OFF);
        return BRUCE_ERR_NO_MEMORY;
    }
    for (int i = 0; i < WEBUI_SHARE_SLOTS; ++i) atomic_store(&s_slot_state[i], SLOT_FREE);
    atomic_store(&s_width, width);
    atomic_store(&s_height, height);
    atomic_store(&s_viewer, WEBUI_SHARE_VIEWING);
    webui_share__waiting();
    uint64_t last_frame = runtime__now();
    while (!atomic_load(&s_stop) && runtime__now() - last_frame < WEBUI_SHARE_IDLE_MS) {
        bruce_input_event_t event;
        bruce_result_t input = input__read(&event, WEBUI_SHARE_POLL_MS);
        if (input == BRUCE_ERR_NOT_FOREGROUND) (void)runtime__delay(WEBUI_SHARE_POLL_MS); /* Behind a menu. */
        if (input == BRUCE_OK && event.action == BRUCE_INPUT_PRESS && event.code == BRUCE_INPUT_CODE_BACK) {
            atomic_store(&s_dismissed, true);
            break;
        }
        int slot = webui_share__next();
        if (slot < 0) continue;
        webui_share__show(slot, pixels, width, height);
        atomic_store(&s_slot_state[slot], SLOT_FREE);
        last_frame = runtime__now();
    }
    atomic_store(&s_viewer, WEBUI_SHARE_OFF);
    webui_share__close_slots();
    memory__free(pixels);
    atomic_store(&s_width, 0);
    atomic_store(&s_height, 0);
    return BRUCE_OK;
}
