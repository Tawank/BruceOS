#include "dialog_message.h"

#include "dialog_gui_common.h"

#include "core/config/config.h"

#include <stdint.h>
#include <string.h>

#include "core_sdk/display.h"
#include "core_sdk/input.h"

/* Mirrors the active font's cell size -- every built-in font is monospace
 * 6x10 today. */
#define DIALOG__CHAR_W 6
#define DIALOG__CHAR_H 10
#define DIALOG__WINDOW_RADIUS 5
#define DIALOG__WINDOW_INSET 4
#define DIALOG__MESSAGE_TITLE_SIZE 2
#define DIALOG__MESSAGE_TEXT_SIZE 1

static bruce_result_t dialog__gui_wait_for_any_key(void) {
    /* Discard whatever's still queued (e.g. the press that opened this
     * screen) so it can't be misread as the dismiss key before the user has
     * even seen the message. */
    (void)input__flush();
    for (;;) {
        bruce_input_event_t ev;
        bruce_result_t result = input__read(&ev, 100);
        if (result == BRUCE_ERR_NOT_FOREGROUND) { return BRUCE_ERR_CANCELLED; }
        if (result == BRUCE_OK && ev.action == BRUCE_INPUT_PRESS) { return BRUCE_OK; }
    }
}

/* Shared frame for dialog__gui_message()/dialog__gui_message_show(): a
 * bordered popup window, same shape as a windowed dialog__choice() (see
 * dialog_choice.c's render_window path), rather than the full-bleed screen
 * every other dialog__gui_* draws. Its title bar is filled with `kind`'s own
 * accent color (success/warning/error, or pri for BRUCE_DIALOG_INFO) instead
 * of the plain pri a windowed choice list uses, so the color itself signals
 * the message's severity at a glance. */
static bruce_result_t
dialog__gui_message_frame(bruce_dialog_kind_t kind, const char *title, const char *message) {
    uint16_t pri, sec, bg, surface, text, text_muted, border, success, warning, error;
    dialog__get_colors(&pri, &sec, &bg, &surface, &text, &text_muted, &border, &success, &warning, &error);
    (void)sec;
    (void)bg;
    (void)text_muted;
    uint16_t accent = kind == BRUCE_DIALOG_SUCCESS   ? success
                      : kind == BRUCE_DIALOG_WARNING ? warning
                      : kind == BRUCE_DIALOG_ERROR   ? error
                                                     : pri;

    bruce_result_t frame_result = display__begin_frame();
    if (frame_result == BRUCE_ERR_NOT_FOREGROUND) { return BRUCE_ERR_CANCELLED; }
    if (frame_result != BRUCE_OK) { return frame_result; }
    /* Same screen-edge padding dialog__choice() gives its own windowed
     * popup, so a message dialog reads as the same widget at the same size. */
    int scale = dialog__ui_scale();
    int title_size = DIALOG__MESSAGE_TITLE_SIZE * scale;
    int text_size = DIALOG__MESSAGE_TEXT_SIZE * scale;
    int radius = DIALOG__WINDOW_RADIUS * scale;
    int left = 12 * scale;
    int top = 8 * scale;
    int viewport_w = display__width() - 2 * left;
    int viewport_h = display__height() - 2 * top;
    int content_left = left + DIALOG__WINDOW_INSET * scale;
    int content_top = top + DIALOG__WINDOW_INSET * scale;
    int content_w = viewport_w - 2 * DIALOG__WINDOW_INSET * scale;

    display__fill_round_rect(left, top, viewport_w, viewport_h, radius, surface);

    int title_h = title != NULL && title[0] != '\0' ? DIALOG__CHAR_H * title_size + 4 * scale : 0;
    if (title_h > 0) {
        /* Flush to the window's square top edge, not content_left/top's
         * inset - display__draw_round_rect() below redraws the rounded
         * outline on top of it, clipping these corners back round. */
        display__fill_rect(left, top, viewport_w, title_h, accent);
        display__set_text_color(config__high_contrast_text_on(accent));
        display__set_text_size(title_size);
        display__set_text_bg_color(accent);
        display__set_cursor(content_left, content_top);
        display__print(title);
    }
    display__draw_round_rect(left, top, viewport_w, viewport_h, radius, border);

    int max_chars = content_w / (DIALOG__CHAR_W * text_size);
    if (max_chars < 1) { max_chars = 1; }

    display__set_text_color(text);
    display__set_text_size(text_size);
    display__set_text_bg_color(surface);
    int message_y = content_top + title_h;
    display__set_cursor(content_left, message_y);

    if (message != NULL) {
        const char *p = message;
        size_t remaining = strlen(message);
        int line_len = 0;
        while (remaining > 0) {
            if (*p == '\n' || line_len >= max_chars) {
                message_y += DIALOG__CHAR_H * text_size;
                display__set_cursor(content_left, message_y);
                line_len = 0;
                if (*p == '\n') {
                    p++;
                    remaining--;
                    continue;
                }
            }
            size_t bytes = dialog__utf8_bytes(p, remaining);
            char glyph[5] = {0};
            memcpy(glyph, p, bytes);
            display__print(glyph);
            line_len++;
            p += bytes;
            remaining -= bytes;
        }
    }

    return display__present();
}

bruce_result_t dialog__gui_message(bruce_dialog_kind_t kind, const char *title, const char *message) {
    bruce_result_t frame_result = dialog__gui_message_frame(kind, title, message);
    if (frame_result != BRUCE_OK) {
        return frame_result == BRUCE_ERR_NOT_FOREGROUND ? BRUCE_ERR_CANCELLED : frame_result;
    }
    return dialog__gui_wait_for_any_key();
}

bruce_result_t dialog__gui_message_show(bruce_dialog_kind_t kind, const char *title, const char *message) {
    bruce_result_t frame_result = dialog__gui_message_frame(kind, title, message);
    return frame_result == BRUCE_ERR_NOT_FOREGROUND ? BRUCE_ERR_CANCELLED : frame_result;
}
