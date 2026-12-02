#include "notification_service.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/config.h"
#include "core_sdk/display.h"
#include "core_sdk/icon.h"
#include "core_sdk/notification.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"

#define NOTIFICATION_SERVICE__PADDING 5      /* Inside the card. */
#define NOTIFICATION_SERVICE__ACCENT 3       /* The coloured bar on its left. */
#define NOTIFICATION_SERVICE__GAP 5          /* Between the icon and the text. */
#define NOTIFICATION_SERVICE__LINE_GAP 2
#define NOTIFICATION_SERVICE__MIN_ICON 16
#define NOTIFICATION_SERVICE__TEXT_LINES 2   /* The text wraps onto this many lines at most. */
#define NOTIFICATION_SERVICE__SCREEN_MARGIN 4
#define NOTIFICATION_SERVICE__MIN_WIDTH 60

static bruce_display_overlay_id_t s_overlay = BRUCE_DISPLAY_OVERLAY_ID_INVALID;
static int16_t s_overlay_width;
static int16_t s_overlay_height;

bruce_display_overlay_id_t notification_service__test_overlay_id(void) { return s_overlay; }

static void notification_service__hide(void) {
    if (s_overlay != BRUCE_DISPLAY_OVERLAY_ID_INVALID) (void)display__overlay_hide(s_overlay);
}

/* The text cut into lines of `columns` characters, at a space where one
 * is near; the last line ends in ".." when the text goes on. */
typedef struct {
    char lines[NOTIFICATION_SERVICE__TEXT_LINES][BRUCE_NOTIFICATION_TEXT_MAX];
    int count;
    int widest; /* In characters. */
} notification_service__wrap_t;

static void notification_service__wrap(const char *text, int columns, notification_service__wrap_t *out) {
    out->count = 0;
    out->widest = 0;
    if (columns < 3) columns = 3;
    while (*text != '\0' && out->count < NOTIFICATION_SERVICE__TEXT_LINES) {
        while (*text == ' ') text++;
        int left = (int)strlen(text);
        int take = left;
        bool last = out->count + 1 == NOTIFICATION_SERVICE__TEXT_LINES;
        if (left > columns) {
            take = columns;
            if (!last) {
                for (int i = columns; i > columns / 2; --i) {
                    if (text[i] == ' ') {
                        take = i;
                        break;
                    }
                }
            }
        }
        char *line = out->lines[out->count++];
        if (last && left > columns) snprintf(line, BRUCE_NOTIFICATION_TEXT_MAX, "%.*s..", columns - 2, text);
        else snprintf(line, BRUCE_NOTIFICATION_TEXT_MAX, "%.*s", take, text);
        /* A message's line breaks and tabs: the card has its own lines. */
        for (char *c = line; *c != '\0'; ++c) {
            if ((unsigned char)*c < ' ') *c = ' ';
        }
        int length = (int)strlen(line);
        if (length > out->widest) out->widest = length;
        text += take;
    }
}

/* Bold: the font drawn twice, a pixel apart. */
static void notification_service__draw_bold(const char *text, int16_t x, int16_t y) {
    (void)display__draw_string(text, x, y);
    (void)display__draw_string(text, (int16_t)(x + 1), y);
}

/* A card in the bottom-right corner: a coloured bar, the icon, the title in
 * bold and the text under it. The overlay is destroyed and recreated on a
 * size change rather than resized in place -- display__overlay_* has no
 * resize call, and pushes are rare enough that this costs nothing that
 * matters. */
static bruce_result_t notification_service__show(const bruce_notification_request_t *request) {
    int screen_w = display__screen_width();
    int screen_h = display__screen_height();
    if (screen_w <= 0 || screen_h <= 0) return BRUCE_ERR_NOT_INITIALIZED;
    int16_t char_w = 0;
    int16_t char_h = 0;
    (void)display__get_font_metrics(&char_w, &char_h);
    if (char_w <= 0 || char_h <= 0) return BRUCE_ERR_NOT_INITIALIZED;

    const bruce_icon_t *icon = request->icon[0] != '\0' ? icon__get(request->icon) : NULL;
    bool has_title = request->title[0] != '\0';
    int max_width = screen_w - 2 * NOTIFICATION_SERVICE__SCREEN_MARGIN;
    int left = NOTIFICATION_SERVICE__ACCENT + NOTIFICATION_SERVICE__PADDING;
    /* The icon spans the title and the first line of text. */
    int icon_size = has_title ? 2 * char_h + NOTIFICATION_SERVICE__LINE_GAP : char_h;
    if (icon_size < NOTIFICATION_SERVICE__MIN_ICON) icon_size = NOTIFICATION_SERVICE__MIN_ICON;
    int text_x = left + (icon != NULL ? icon_size + NOTIFICATION_SERVICE__GAP : 0);
    int columns = (max_width - text_x - NOTIFICATION_SERVICE__PADDING) / char_w;

    static notification_service__wrap_t s_wrap;
    notification_service__wrap(request->text, columns, &s_wrap);
    char title[BRUCE_NOTIFICATION_TITLE_MAX];
    int title_length = (int)strlen(request->title);
    if (title_length > columns) snprintf(title, sizeof(title), "%.*s..", columns - 2, request->title);
    else snprintf(title, sizeof(title), "%s", request->title);
    title_length = (int)strlen(title);

    int widest = s_wrap.widest > title_length ? s_wrap.widest : title_length;
    int width = text_x + widest * char_w + (has_title ? 1 : 0) + NOTIFICATION_SERVICE__PADDING;
    if (width < NOTIFICATION_SERVICE__MIN_WIDTH) width = NOTIFICATION_SERVICE__MIN_WIDTH;
    if (width > max_width) width = max_width;
    int lines = (has_title ? 1 : 0) + s_wrap.count;
    int text_h = lines * char_h + (lines - 1) * NOTIFICATION_SERVICE__LINE_GAP;
    int content_h = icon != NULL && icon_size > text_h ? icon_size : text_h;
    int height = content_h + 2 * NOTIFICATION_SERVICE__PADDING;
    int16_t x = (int16_t)(screen_w - width - NOTIFICATION_SERVICE__SCREEN_MARGIN);
    int16_t y = (int16_t)(screen_h - height - NOTIFICATION_SERVICE__SCREEN_MARGIN);

    if (s_overlay != BRUCE_DISPLAY_OVERLAY_ID_INVALID && (s_overlay_width != width || s_overlay_height != height)) {
        (void)display__overlay_destroy(s_overlay);
        s_overlay = BRUCE_DISPLAY_OVERLAY_ID_INVALID;
    }
    if (s_overlay == BRUCE_DISPLAY_OVERLAY_ID_INVALID) {
        bruce_result_t result = display__overlay_create(x, y, (int16_t)width, (int16_t)height, &s_overlay);
        if (result != BRUCE_OK) return result;
        s_overlay_width = (int16_t)width;
        s_overlay_height = (int16_t)height;
    } else {
        (void)display__overlay_move(s_overlay, x, y);
    }

    bruce_result_t result = display__overlay_begin(s_overlay);
    if (result != BRUCE_OK) return result;
    uint16_t accent = config__get_color_primary();
    (void)display__fill_rect(0, 0, (int16_t)width, (int16_t)height, config__get_color_surface());
    (void)display__draw_rect(0, 0, (int16_t)width, (int16_t)height, config__get_color_border());
    (void)display__fill_rect(0, 0, NOTIFICATION_SERVICE__ACCENT, (int16_t)height, accent);
    int text_y = NOTIFICATION_SERVICE__PADDING + (content_h - text_h) / 2;
    if (icon != NULL) {
        int icon_y = NOTIFICATION_SERVICE__PADDING + (content_h - icon_size) / 2;
        (void)display__draw_bitmap_scaled(
            (int16_t)left, (int16_t)icon_y, icon->bits, icon->width, icon->height, (int16_t)icon_size,
            (int16_t)icon_size, accent
        );
    }
    (void)display__set_text_size(1);
    (void)display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
    if (has_title) {
        (void)display__set_text_color(config__get_color_text());
        notification_service__draw_bold(title, (int16_t)text_x, (int16_t)text_y);
        text_y += char_h + NOTIFICATION_SERVICE__LINE_GAP;
        (void)display__set_text_color(config__get_color_text_muted());
    } else {
        (void)display__set_text_color(config__get_color_text());
    }
    for (int i = 0; i < s_wrap.count; ++i) {
        (void)display__draw_string(s_wrap.lines[i], (int16_t)text_x, (int16_t)text_y);
        text_y += char_h + NOTIFICATION_SERVICE__LINE_GAP;
    }
    (void)display__overlay_end(s_overlay);
    return display__overlay_show(s_overlay);
}

/* "title: text" on the pusher's console. That has to be the *pusher's*
 * session, captured at push time (see notification__push()) -- this
 * service is its own background process, so stdio__printf() here would
 * route to this process's own (normally absent) session instead, landing
 * on the physical serial console no matter which session pushed. */
static void notification_service__print(const bruce_notification_request_t *request) {
    if (request->title[0] != '\0') {
        (void)stdio__write_to(request->session, request->title, strlen(request->title));
        if (request->text[0] != '\0') (void)stdio__write_to(request->session, ": ", 2);
    }
    (void)stdio__write_to(request->session, request->text, strlen(request->text));
    (void)stdio__write_to(request->session, "\n", 1);
}

int notification_service_main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        stdio__printf("The notification service.\n");
        return BRUCE_OK;
    }
    bool visible = false;
    uint64_t deadline_ms = 0;
    static bruce_notification_request_t s_request;
    for (;;) {
        uint32_t wait_ms = UINT32_MAX;
        if (visible) {
            uint64_t now = runtime__now();
            wait_ms = deadline_ms > now ? (uint32_t)(deadline_ms - now) : 0;
        }
        bruce_result_t result = notification__wait_request(&s_request, wait_ms);
        if (result == BRUCE_OK && s_request.dismiss) {
            notification_service__hide();
            visible = false;
        } else if (result == BRUCE_OK && s_request.gui_requested) {
            if (notification_service__show(&s_request) == BRUCE_OK) {
                visible = true;
                deadline_ms = runtime__now() + s_request.duration_ms;
            }
        } else if (result == BRUCE_OK) {
            /* Pushed by a process launched without GUI interaction (a typed
             * console command): a banner nobody watching the console would see. */
            notification_service__print(&s_request);
        } else if (visible) {
            /* Timed out waiting for the next request: this notification's
             * duration has elapsed with nothing new queued behind it. */
            notification_service__hide();
            visible = false;
        }
    }
}
