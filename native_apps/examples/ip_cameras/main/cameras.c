#include <stdio.h>
#include <string.h>

#include "bruce_sdk.h"
#include "camera_list.h"
#include "mjpeg.h"

#define CAM_BUFFER_BYTES (1536u * 1024u) /* The largest picture (or stream backlog) taken. */
#define CAM_READS_PER_POLL 8
#define CAM_TIMEOUT_MS 15000u
#define CAM_REFRESH_MS 30000u /* Snapshots: fetched again this often. */
#define CAM_RETRY_MS 5000u    /* After a failure, or a stream that ended. */
#define CAM_REDRAW_MS 1000u   /* For the "seconds ago" text. */
#define CAM_POLL_MS 20u
#define CAM_IDLE_MS 100u

static const char *const s_headers[] = {"User-Agent", "BruceOS-Cameras/1.0"};

typedef struct {
    camera_list_t list;
    bruce_dialog_choice_t *choices;
    size_t index; /* The camera shown. */

    bruce_http_job_id_t job;
    bool job_active;
    bool connecting; /* Getting online before the request. */
    uint8_t *buffer; /* Bytes of the response not yet shown. */
    size_t length;
    int frames;           /* Pictures shown from this response: more than one is a stream. */
    uint64_t next_fetch;  /* When to ask again; 0 for not planned. */

    image_bitmap_t bitmap;
    bool has_bitmap;
    uint64_t shown_at;
    unsigned fps_tenths; /* Frames per 10 s. */
    uint64_t fps_since;
    int fps_frames;
    char status[64]; /* Loading, or why there is no picture. */
    bool dirty;
    uint64_t drawn_at;
} cam_t;

static const bruce_image_draw_options_t s_draw = {
    .center = true,
    .fit = true,
    .background = BRUCE_COLOR_BLACK,
};

/* ---- Fetching ----------------------------------------------------------------- */

static void cam__stop(cam_t *cam) {
    if (cam->job_active) http__request_cancel(cam->job);
    cam->job_active = false;
    cam->connecting = false;
    cam->next_fetch = 0;
    cam->length = 0;
}

static void cam__fail(cam_t *cam, const char *why) {
    cam__stop(cam);
    snprintf(cam->status, sizeof(cam->status), "%s", why);
    cam->next_fetch = runtime__now() + CAM_RETRY_MS;
    cam->dirty = true;
}

static void cam__request(cam_t *cam) {
    bruce_http_request_t request = {
        .url = cam->list.items[cam->index].url,
        .method = "GET",
        .headers = s_headers,
        .header_count = 1,
        .timeout_ms = CAM_TIMEOUT_MS,
        .max_response_bytes = SIZE_MAX, /* A stream never ends. */
        .stream = true,
    };
    cam->length = 0;
    cam->frames = 0;
    cam->fps_tenths = 0;
    cam->fps_frames = 0;
    cam->fps_since = runtime__now();
    cam->job_active = http__request_start(&request, &cam->job) == BRUCE_OK;
    if (!cam->job_active) cam__fail(cam, "Could not connect");
}

static void cam__fetch(cam_t *cam) {
    cam__stop(cam);
    if (net__is_online()) cam__request(cam);
    else if (net__connect_start() == BRUCE_OK) cam->connecting = true;
    else cam__fail(cam, "No internet connection");
}

/* Opens camera `index`, forgetting the last one's picture. */
static void cam__open(cam_t *cam, size_t index) {
    cam->index = index;
    if (cam->has_bitmap) image__bitmap_release(&cam->bitmap);
    cam->has_bitmap = false;
    snprintf(cam->status, sizeof(cam->status), "Loading...");
    cam->dirty = true;
    cam__fetch(cam);
}

static bool cam__show(cam_t *cam, const uint8_t *data, size_t length) {
    image_bitmap_t bitmap = {0};
    if (image__get_bitmap_from_memory(data, length, &s_draw, &bitmap) != BRUCE_OK) return false;
    if (cam->has_bitmap) image__bitmap_release(&cam->bitmap);
    cam->bitmap = bitmap;
    cam->has_bitmap = true;
    cam->status[0] = '\0';
    uint64_t now = runtime__now();
    cam->shown_at = now;
    cam->frames++;
    cam->fps_frames++;
    if (now - cam->fps_since >= 2000) {
        cam->fps_tenths = (unsigned)((uint64_t)cam->fps_frames * 10000u / (now - cam->fps_since));
        cam->fps_since = now;
        cam->fps_frames = 0;
    }
    cam->dirty = true;
    return true;
}

static void cam__drop(cam_t *cam, size_t count) {
    if (count >= cam->length) {
        cam->length = 0;
        return;
    }
    memmove(cam->buffer, cam->buffer + count, cam->length - count);
    cam->length -= count;
}

/* Shows the newest complete picture in the buffer, skipping older ones a
 * stream delivered meanwhile, and keeps what follows it. */
static void cam__take_frames(cam_t *cam) {
    for (;;) {
        long start = mjpeg__find_start(cam->buffer, cam->length, 0);
        if (start < 0) {
            /* A stream's part headers; a snapshot's body is kept whole in
             * case it is no JPEG (a PNG) to decode once it ends. */
            if (cam->frames > 0 && cam->length > 2) cam__drop(cam, cam->length - 2);
            return;
        }
        if (start > 0) cam__drop(cam, (size_t)start);
        long length = mjpeg__length(cam->buffer, cam->length);
        if (length == 0) return;
        if (length < 0) {
            cam__drop(cam, 2);
            continue;
        }
        long next = mjpeg__find_start(cam->buffer, cam->length, (size_t)length);
        if (next > 0 && mjpeg__length(cam->buffer + next, cam->length - (size_t)next) > 0) {
            cam__drop(cam, (size_t)next);
            continue;
        }
        if (!cam__show(cam, cam->buffer, (size_t)length) && cam->frames == 0) {
            snprintf(cam->status, sizeof(cam->status), "Can't show this picture");
            cam->dirty = true;
        }
        cam__drop(cam, (size_t)length);
    }
}

static void cam__finished(cam_t *cam, bruce_result_t result) {
    cam->job_active = false;
    if (result != BRUCE_OK) {
        if (cam->frames == 0) {
            char why[64];
            snprintf(why, sizeof(why), "Failed: %s", result__to_string(result));
            cam__fail(cam, why);
        } else {
            cam->next_fetch = runtime__now() + CAM_RETRY_MS;
        }
        return;
    }
    /* A body without a complete JPEG: a PNG, or a JPEG with no end marker. */
    if (cam->frames == 0 && cam->length > 0 && !cam__show(cam, cam->buffer, cam->length)) {
        cam__fail(cam, "Not a picture");
        return;
    }
    if (cam->frames == 0) {
        cam__fail(cam, "Empty response");
        return;
    }
    cam->length = 0;
    cam->next_fetch = runtime__now() + (cam->frames > 1 ? CAM_RETRY_MS : CAM_REFRESH_MS);
}

static void cam__poll(cam_t *cam) {
    if (cam->connecting) {
        bruce_result_t result = net__connect_poll();
        if (result == BRUCE_OK) {
            cam->connecting = false;
            cam__request(cam);
        } else if (result != BRUCE_ERR_BUSY) {
            cam__fail(cam, "No internet connection");
        }
        return;
    }
    if (!cam->job_active) {
        if (cam->next_fetch != 0 && runtime__now() >= cam->next_fetch) cam__fetch(cam);
        return;
    }
    for (int i = 0; i < CAM_READS_PER_POLL; ++i) {
        if (cam->length == CAM_BUFFER_BYTES) {
            cam__fail(cam, "Picture too large");
            return;
        }
        size_t got = 0;
        int status = 0;
        bruce_result_t result =
            http__request_read(cam->job, cam->buffer + cam->length, CAM_BUFFER_BYTES - cam->length, &got, &status);
        if (result == BRUCE_ERR_BUSY) return;
        if (status != 0 && status != 200) {
            char why[32];
            snprintf(why, sizeof(why), "HTTP error %d", status);
            cam__fail(cam, why);
            return;
        }
        if (result != BRUCE_OK || got == 0) {
            cam__finished(cam, result);
            return;
        }
        cam->length += got;
        cam__take_frames(cam);
    }
}

/* ---- Viewer ------------------------------------------------------------------- */

static void cam__text(const char *text, int16_t x, int16_t y, bool right) {
    if (right) (void)display__draw_right_string(text, x, y);
    else (void)display__draw_string(text, x, y);
}

static void cam__draw(cam_t *cam) {
    cam->dirty = false;
    cam->drawn_at = runtime__now();
    if (display__begin_frame() != BRUCE_OK) return;
    int width = display__width();
    int height = display__height();
    (void)display__fill_screen(BRUCE_COLOR_BLACK);
    if (cam->has_bitmap) (void)image__draw_bitmap(&cam->bitmap, &s_draw);

    (void)display__set_text_size(1);
    (void)display__set_text_color(BRUCE_COLOR_WHITE);
    (void)display__set_text_bg_color(BRUCE_COLOR_BLACK);
    int16_t char_width = 6, char_height = 8;
    (void)display__get_font_metrics(&char_width, &char_height);
    int16_t bottom = (int16_t)(height - char_height - 1);

    const camera_t *camera = &cam->list.items[cam->index];
    char text[96];
    snprintf(text, sizeof(text), "%s", camera->name);
    cam__text(text, 1, 1, false);
    snprintf(text, sizeof(text), "%u/%u", (unsigned)cam->index + 1, (unsigned)cam->list.count);
    cam__text(text, (int16_t)(width - 1), 1, true);

    if (!cam->has_bitmap) {
        (void)display__draw_centre_string(cam->status, (int16_t)(width / 2), (int16_t)((height - char_height) / 2));
    } else if (cam->status[0] != '\0') {
        cam__text(cam->status, 1, bottom, false);
    } else if (cam->frames > 1) {
        snprintf(text, sizeof(text), "LIVE %u.%u fps", cam->fps_tenths / 10, cam->fps_tenths % 10);
        cam__text(text, 1, bottom, false);
    } else {
        unsigned seconds = (unsigned)((runtime__now() - cam->shown_at) / 1000u);
        if (seconds < 60) snprintf(text, sizeof(text), "Fetched %u s ago", seconds);
        else snprintf(text, sizeof(text), "Fetched %u min ago", seconds / 60);
        cam__text(text, 1, bottom, false);
    }
    if (cam->has_bitmap && (cam->job_active || cam->connecting)) cam__text("...", (int16_t)(width - 1), bottom, true);
    (void)display__present();
}

static void cam__step(cam_t *cam, int by) {
    size_t count = cam->list.count;
    cam__open(cam, (by < 0 ? cam->index + count - 1 : cam->index + 1) % count);
}

/* Shows camera `index` until Back. */
static void cam__view(cam_t *cam, size_t index) {
    (void)input__flush();
    cam__open(cam, index);
    for (;;) {
        cam__poll(cam);
        if (cam->dirty || runtime__now() - cam->drawn_at >= CAM_REDRAW_MS) cam__draw(cam);
        bool busy = cam->job_active || cam->connecting;
        bruce_input_event_t event;
        bruce_result_t result = input__read(&event, busy ? CAM_POLL_MS : CAM_IDLE_MS);
        if (result == BRUCE_ERR_NOT_FOREGROUND) {
            if (!display__await_redraw()) (void)runtime__delay(CAM_IDLE_MS);
            cam->dirty = true;
            continue;
        }
        if (result == BRUCE_ERR_TIMEOUT) continue;
        if (result != BRUCE_OK) break;
        if (event.action != BRUCE_INPUT_PRESS) continue;
        if (event.type == BRUCE_INPUT_TOUCH) {
            /* Left third back, right third forward, middle fetches again. */
            int third = display__width() / 3;
            if (event.x < third) cam__step(cam, -1);
            else if (event.x >= 2 * third) cam__step(cam, 1);
            else cam__fetch(cam);
            continue;
        }
        switch (event.code) {
            case BRUCE_INPUT_CODE_BACK: cam__stop(cam); return;
            case BRUCE_INPUT_CODE_LEFT:
            case BRUCE_INPUT_CODE_UP:
            case BRUCE_INPUT_CODE_PREV: cam__step(cam, -1); break;
            case BRUCE_INPUT_CODE_RIGHT:
            case BRUCE_INPUT_CODE_DOWN:
            case BRUCE_INPUT_CODE_NEXT: cam__step(cam, 1); break;
            case BRUCE_INPUT_CODE_SELECT:
                snprintf(cam->status, sizeof(cam->status), "Refreshing...");
                cam->dirty = true;
                cam__fetch(cam);
                break;
            default: break;
        }
    }
    cam__stop(cam);
}

/* ---- List --------------------------------------------------------------------- */

static void cam__add(cam_t *cam) {
    char name[CAMERA_NAME_MAX] = "";
    char url[CAMERA_URL_MAX] = "";
    if (dialog__text_input("Add camera", "Address of a JPEG or MJPEG", "http://", false, url, sizeof(url)) != BRUCE_OK)
        return;
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
        (void)dialog__message(BRUCE_DIALOG_ERROR, "Add camera", "The address must start with http:// or https://");
        return;
    }
    if (dialog__text_input("Add camera", "Name", NULL, false, name, sizeof(name)) != BRUCE_OK) return;
    bruce_result_t result = camera_list__add(&cam->list, name, url);
    if (result != BRUCE_OK) {
        (void)dialog__message(
            BRUCE_DIALOG_ERROR, "Add camera",
            result == BRUCE_ERR_RESOURCE_LIMIT ? "The list is full" : "Could not save the camera"
        );
    }
}

static void cam__remove(cam_t *cam, size_t index) {
    static const bruce_dialog_choice_t answers[] = {
        {.label = "Remove", .icon_name = "delete"},
        {.label = "Keep"},
    };
    size_t answer = 1;
    if (dialog__choice("Remove camera?", cam->list.items[index].name, answers, 2, &answer) != BRUCE_OK || answer != 0)
        return;
    if (camera_list__remove(&cam->list, index) != BRUCE_OK)
        (void)dialog__message(BRUCE_DIALOG_ERROR, "Cameras", "Could not save the list");
}

static void cam__list(cam_t *cam) {
    size_t selected = 0;
    for (;;) {
        size_t count = cam->list.count;
        for (size_t i = 0; i < count; ++i) {
            cam->choices[i] = (bruce_dialog_choice_t){
                .label = cam->list.items[i].name,
                .icon_name = "camera",
                .right_text = cam->list.items[i].place,
            };
        }
        cam->choices[count] = (bruce_dialog_choice_t){.label = "Add camera", .icon_name = "plus"};
        bool long_press = false;
        bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .long_press = true,
            .out_long_press = &long_press,
        };
        if (dialog__choice_ex("Cameras", NULL, cam->choices, count + 1, &selected, &options) != BRUCE_OK) return;
        if (selected == count) cam__add(cam);
        else if (long_press && cam->list.items[selected].user) cam__remove(cam, selected);
        else cam__view(cam, selected);
        if (selected > cam->list.count) selected = cam->list.count;
    }
}

int app_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    cam_t *cam = memory__calloc(1, sizeof(*cam));
    if (cam == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = camera_list__load(&cam->list);
    if (result == BRUCE_OK) {
        cam->choices = memory__calloc(cam->list.capacity + 1, sizeof(*cam->choices));
        /* PSRAM where there is some; never swap, which can't be written directly. */
        cam->buffer = (uint8_t *)memory__external_malloc_writable(CAM_BUFFER_BYTES);
        if (cam->choices == NULL || cam->buffer == NULL) result = BRUCE_ERR_NO_MEMORY;
    }
    if (result == BRUCE_OK) cam__list(cam);
    else (void)dialog__message(BRUCE_DIALOG_ERROR, "Cameras", "Not enough memory");

    if (cam->has_bitmap) image__bitmap_release(&cam->bitmap);
    if (cam->buffer != NULL) (void)memory__external_free(cam->buffer);
    memory__free(cam->choices);
    camera_list__free(&cam->list);
    memory__free(cam);
    return result;
}
