#include "dialog_gui_common.h"

#include "core/config/config.h"
#include "core_sdk/display.h"

#define DIALOG__TEXT_SIZE 1
#define DIALOG__WIDE_DISPLAY_MIN_WIDTH 200
#define DIALOG__LIST_TEXT_SIZE_WIDE 2

void dialog__get_colors(
    uint16_t *pri, uint16_t *sec, uint16_t *bg, uint16_t *surface, uint16_t *text, uint16_t *text_muted,
    uint16_t *border, uint16_t *success, uint16_t *warning, uint16_t *error
) {
    config__get_colors_internal(pri, sec, bg, surface, text, text_muted, border, success, warning, error);
}

int dialog__ui_scale(void) { return display__ui_scale(); }

int dialog__default_list_text_size(void) {
    int scale = dialog__ui_scale();
    int size = display__width() / scale >= DIALOG__WIDE_DISPLAY_MIN_WIDTH ? DIALOG__LIST_TEXT_SIZE_WIDE
                                                                           : DIALOG__TEXT_SIZE;
    return size * scale;
}

size_t dialog__utf8_bytes(const char *text, size_t remaining) {
    unsigned char first = (unsigned char)text[0];
    size_t bytes = 1;
    if (first >= 0xC2 && first <= 0xDF) bytes = 2;
    else if (first >= 0xE0 && first <= 0xEF) bytes = 3;
    else if (first >= 0xF0 && first <= 0xF4) bytes = 4;
    if (bytes > remaining) return 1;
    for (size_t i = 1; i < bytes; ++i) {
        if (((unsigned char)text[i] & 0xC0) != 0x80) return 1;
    }
    return bytes;
}
