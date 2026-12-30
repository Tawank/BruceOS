#include "dialog_choice.h"

#include "dialog_gui_common.h"

#include "core/config/config.h"
#include "core/display/display.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/display.h"
#include "core_sdk/icon.h"
#include "core_sdk/input.h"
#include "core_sdk/process.h"
#include "core_sdk/runtime.h"

/* Mirrors the active font's cell size (display__get_font_metrics()) as
 * compile-time constants -- every built-in font is monospace 6x10 today. */
#define DIALOG__CHAR_W 6
#define DIALOG__CHAR_H 10
#define DIALOG__TEXT_SIZE 1
#define DIALOG__MARGIN 2
#define DIALOG__WINDOW_RADIUS 5
#define DIALOG__WINDOW_INSET 4
#define DIALOG__OVERFLOW_MARKER ">"
#define DIALOG__MARQUEE_INITIAL_DELAY_MS 700u
#define DIALOG__MARQUEE_STEP_MS 180u
#define DIALOG__MARQUEE_END_DELAY_MS 700u
/* How long a SELECT press must be held before dialog__gui_choice() resolves
 * it as a long press instead of an instant selection - see
 * bruce_dialog_options_t.long_press. */
#define DIALOG__LONG_PRESS_MS 500u
/* Width of, and gap before, the scrollbar dialog__gui_choice() draws down the
 * right edge of a list that doesn't fit on one page. */
#define DIALOG__SCROLLBAR_W 4
#define DIALOG__SCROLLBAR_GAP 3
/* Minimum row height on touchscreens, so a row fits a fingertip. */
#define DIALOG__TOUCH_ROW_H 32
/* How long a tapped row stays highlighted before the dialog returns. */
#define DIALOG__TAP_FLASH_MS 50
/* Under a title bar, between it and the first row. */
#define DIALOG__LIST_GAP 3
/* BRUCE_DIALOG_STYLE_POPUP: the panel's distance from the screen's edges, and its rows' font size. */
#define DIALOG__POPUP_PAD_X 12
#define DIALOG__POPUP_PAD_Y 8
#define DIALOG__POPUP_TEXT_SIZE 2
/* BRUCE_DIALOG_LAYOUT_GRID: columns when not set; the gap between columns
 * (and at the sides), and between rows (and at the top); the space between an icon
 * and its cell's edges, and between the icon and its label; and the rows
 * kept on screen, shrinking the cells, before showing fewer. */
#define DIALOG__GRID_COLUMNS 4
#define DIALOG__GRID_GAP 4
#define DIALOG__GRID_ROW_GAP 8
#define DIALOG__GRID_ICON_PAD 8
#define DIALOG__GRID_LABEL_GAP 4
#define DIALOG__GRID_MIN_ROWS 2
#define DIALOG__GRID_MIN_ICON 24 /* Times the UI scale: the icons' own size. Smaller, a grid is a list. */

/* -------------------------------------------------------------------------- */
/* Window renderer registry                                                   */
/* -------------------------------------------------------------------------- */

static bruce_dialog_window_renderer_t s_window_renderer;
static void *s_window_renderer_context;
static bool s_window_renderer_set;

const bruce_dialog_options_t dialog__window_options = {.style = BRUCE_DIALOG_STYLE_WINDOW};

void dialog__set_window_renderer(const bruce_dialog_window_renderer_t *renderer, void *context) {
    if (renderer == NULL) {
        s_window_renderer_set = false;
        s_window_renderer_context = NULL;
        return;
    }
    s_window_renderer = *renderer;
    s_window_renderer_context = context;
    s_window_renderer_set = true;
}

/* -------------------------------------------------------------------------- */
/* Row label rendering                                                        */
/* -------------------------------------------------------------------------- */

static size_t dialog__utf8_columns(const char *text) {
    size_t length = strlen(text);
    size_t columns = 0;
    for (size_t offset = 0; offset < length; columns++) {
        offset += dialog__utf8_bytes(text + offset, length - offset);
    }
    return columns;
}

static size_t dialog__utf8_offset(const char *text, size_t wanted_column) {
    size_t length = strlen(text);
    size_t offset = 0;
    for (size_t column = 0; offset < length && column < wanted_column; column++) {
        offset += dialog__utf8_bytes(text + offset, length - offset);
    }
    return offset;
}

static void dialog__copy_utf8_columns(
    char *output, size_t capacity, const char *text, size_t first_column, size_t column_count
) {
    size_t text_length = strlen(text);
    size_t start = dialog__utf8_offset(text, first_column);
    size_t end = start;
    for (size_t column = 0; end < text_length && column < column_count; column++) {
        size_t bytes = dialog__utf8_bytes(text + end, text_length - end);
        if (end - start + bytes >= capacity) break;
        end += bytes;
    }
    size_t length = end - start;
    memcpy(output, text + start, length);
    output[length] = 0;
}

/* The display text API wraps at the viewport edge. Idle overflowing rows use
 * one right-pointing marker; the selected row pauses, scrolls to its end,
 * pauses there, and repeats so every UTF-8 column can be read. */
static void dialog__gui_draw_row_label(
    const char *label, int x, int y, int max_width, int text_size, bool selected, uint64_t selected_for_ms,
    bool *out_overflow
) {
    if (label == NULL || max_width <= 0) { return; }
    int max_chars = max_width / (DIALOG__CHAR_W * text_size);
    if (max_chars <= 0) { return; }

    size_t columns = dialog__utf8_columns(label);
    if (columns <= (size_t)max_chars) {
        display__set_cursor(x, y);
        display__print(label);
        return;
    }
    if (out_overflow != NULL) *out_overflow = true;

    /* On the heap: this runs at the bottom of deep dialog call chains
     * (e.g. bruce_launcher's 4 KB stack). A slice of the label plus the
     * marker always fits in the label's own length plus the marker's. */
    size_t capacity = strlen(label) + sizeof(DIALOG__OVERFLOW_MARKER);
    char *rendered = (char *)malloc(capacity);
    if (rendered == NULL) { return; }
    if (!selected) {
        size_t visible_columns = max_chars > 1 ? (size_t)max_chars - 1u : 0u;
        dialog__copy_utf8_columns(rendered, capacity, label, 0, visible_columns);
        strcat(rendered, DIALOG__OVERFLOW_MARKER);
        display__set_cursor(x, y);
        display__print(rendered);
        free(rendered);
        return;
    }

    size_t maximum_offset = columns - (size_t)max_chars;
    uint64_t cycle_ms = DIALOG__MARQUEE_INITIAL_DELAY_MS + maximum_offset * DIALOG__MARQUEE_STEP_MS +
                        DIALOG__MARQUEE_END_DELAY_MS;
    uint64_t phase_ms = cycle_ms > 0 ? selected_for_ms % cycle_ms : 0;
    size_t first_column = 0;
    if (phase_ms > DIALOG__MARQUEE_INITIAL_DELAY_MS) {
        uint64_t scrolling_ms = phase_ms - DIALOG__MARQUEE_INITIAL_DELAY_MS;
        first_column = (size_t)(scrolling_ms / DIALOG__MARQUEE_STEP_MS) + 1u;
        if (first_column > maximum_offset) first_column = maximum_offset;
    }
    dialog__copy_utf8_columns(rendered, capacity, label, first_column, (size_t)max_chars);
    display__set_cursor(x, y);
    display__print(rendered);
    free(rendered);
}

/* Thin vertical scrollbar for a list that scrolls: a track from (x, y) down
 * `h` px, with a thumb sized to the visible fraction of `total` rows and
 * positioned at `window_start`'s fraction of the scrollable range. No-ops
 * when everything already fits (total <= visible). */
static void dialog__gui_draw_scrollbar(
    int x, int y, int h, int window_start, int visible, int total, uint16_t track_color, uint16_t thumb_color,
    int scale
) {
    if (total <= visible || h <= 4 || visible <= 0) return;
    int bar_w = DIALOG__SCROLLBAR_W * scale;
    display__draw_rect(x, y, bar_w, h, track_color);
    int thumb_h = h * visible / total;
    if (thumb_h < 6 * scale) thumb_h = 6 * scale;
    if (thumb_h > h) thumb_h = h;
    int max_scroll = total - visible;
    int thumb_y = max_scroll > 0 ? y + (h - thumb_h) * window_start / max_scroll : y;
    display__fill_rect(x, thumb_y, bar_w, thumb_h, thumb_color);
}

/* -------------------------------------------------------------------------- */
/* List and grid rendering                                                    */
/* -------------------------------------------------------------------------- */

/* Draws one page of a choice list into the viewport described by `list_y`/
 * `content_left`/`content_w`, highlighting `selected` and, for a list longer
 * than one page, a trailing scrollbar `list_h` px tall. Row `i` of the page
 * is `choices[order != NULL ? order[i] : i]` -- `order` lists a filtered
 * subset of `choices` (a search) without copying entries around. Sets
 * `*out_selected_overflows` when the selected row's label didn't fit and
 * scrolls, telling the caller to keep redrawing on a timer for it. */
/* A disabled row's text: the theme's text colour blended halfway to the
 * background, so it reads as muted on both light and dark themes. */
static bruce_display_color_t dialog__dim_color(bruce_display_color_t fg, bruce_display_color_t bg) {
    unsigned r = ((((fg >> 11) & 0x1F) + ((bg >> 11) & 0x1F)) / 2) & 0x1F;
    unsigned g = ((((fg >> 5) & 0x3F) + ((bg >> 5) & 0x3F)) / 2) & 0x3F;
    unsigned b = (((fg & 0x1F) + (bg & 0x1F)) / 2) & 0x1F;
    return (bruce_display_color_t)((r << 11) | (g << 5) | b);
}

static void dialog__gui_choice_draw_list(
    const bruce_dialog_choice_t *choices, const int *order, int total, int selected, int first_visible,
    int items_per_page, int list_y, int content_left, int content_w, int row_h, int list_h, int text_size,
    int scale, bruce_display_color_t background_color, bruce_display_color_t text_color,
    bruce_display_color_t selected_color, bruce_display_color_t selected_text_color, uint16_t border, uint64_t now,
    uint64_t selected_at, bool *out_selected_overflows
) {
    int margin = DIALOG__MARGIN * scale;
    /* One row more than fits, cut at the list's bottom edge, shows that the list scrolls. */
    int last_visible = first_visible + items_per_page;
    if (last_visible >= total) { last_visible = total - 1; }
    *out_selected_overflows = false;
    display__set_clip(content_left, list_y, content_w, list_h);

    /* A list longer than one page loses a strip on its right edge to a
     * scrollbar; every row's fill and label shrink to make room for it
     * rather than being drawn under it. */
    bool list_scrollable = total > items_per_page;
    int row_w = list_scrollable ? content_w - (DIALOG__SCROLLBAR_W + DIALOG__SCROLLBAR_GAP) * scale : content_w;

    int text_h = DIALOG__CHAR_H * text_size;
    for (int i = first_visible; i <= last_visible; ++i) {
        int index = order != NULL ? order[i] : i;
        int row_y = list_y + (i - first_visible) * row_h;
        int y = row_y + (row_h - text_h) / 2 - 1; /* Text top: centered in the row. */
        bool is_selected = i == selected;
        bruce_display_color_t row_text;
        if (is_selected) {
            display__fill_rect(content_left, row_y, row_w, row_h, selected_color);
            row_text = selected_text_color;
        } else {
            row_text = choices[index].disabled ? dialog__dim_color(text_color, background_color) : text_color;
        }
        display__set_text_color(row_text);
        display__set_text_size(text_size);
        display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
        int label_left = content_left + margin;
        int label_right = content_left + row_w - margin;
        const bruce_icon_t *icon = icon__get(choices[index].icon_name);
        if (icon != NULL) {
            int icon_size = text_h;
            display__draw_bitmap_scaled(
                label_left,
                y + 1,
                icon->bits,
                icon->width,
                icon->height,
                icon_size,
                icon_size,
                row_text
            );
            label_left += icon_size + margin;
        }
        if (choices[index].right_text != NULL && choices[index].right_text[0] != '\0') {
            display__draw_right_string(choices[index].right_text, label_right, y + 1);
            label_right -= (int)dialog__utf8_columns(choices[index].right_text) * DIALOG__CHAR_W * text_size +
                           margin;
        }
        dialog__gui_draw_row_label(
            choices[index].label,
            label_left,
            y + 1,
            label_right - label_left,
            text_size,
            is_selected,
            now - selected_at,
            is_selected ? out_selected_overflows : NULL
        );
    }
    display__clear_clip();

    if (list_scrollable) {
        dialog__gui_draw_scrollbar(
            content_left + row_w + DIALOG__SCROLLBAR_GAP * scale, list_y, list_h, first_visible, items_per_page,
            total, border, text_color, scale
        );
    }
}

/* Rows of the list or the grid: `cols` choices to a row (1 in a list), `rows`
 * of them on screen, a new one every `row_h`, `width` wide in all once a
 * scrollbar has its strip. A grid's cells are `cell_w` by `cell_h`, `gap`
 * apart across and `row_gap` down, the first at (`left`, `top`) in the list area.
 * Shared by drawing, keys and touch. */
typedef struct {
    bool grid;
    bool labels;
    int cols, rows, total_rows;
    int row_h, cell_w, cell_h, width;
    int gap, row_gap, left, top;
    int icon_size;
    int scale;
} dialog__choice_rows_t;

/* An icon as big as `room` takes, snapped to a multiple of 36, one and a
 * half times the icons' 24px, so their 2px lines come out an even 3px each
 * step: 36 or 72, times the UI scale. */
static int dialog__grid_icon_size(int room, int scale) {
    if (room >= 72 * scale) return 72 * scale;
    if (room >= 36) return room - room % 36;
    return room < 16 ? 16 : room;
}

/* The grid in `width` by `list_h`: cells sized by the width and their
 * content, never stretched to the height; as many rows as fit (at least
 * DIALOG__GRID_MIN_ROWS, shrinking the cells for them if need be), from
 * the top. */
static void dialog__grid_fit(dialog__choice_rows_t *r, int width, int list_h) {
    int scale = r->scale;
    int gap = DIALOG__GRID_GAP * scale;
    int row_gap = DIALOG__GRID_ROW_GAP * scale;
    int pad = DIALOG__GRID_ICON_PAD * scale;
    int label_h = r->labels ? (DIALOG__CHAR_H + DIALOG__GRID_LABEL_GAP) * scale : 0;
    r->gap = gap;
    r->row_gap = row_gap;
    r->width = width;
    r->cell_w = (width - (r->cols + 1) * gap) / r->cols;
    if (r->cell_w < 1) r->cell_w = 1;
    r->icon_size = dialog__grid_icon_size(r->cell_w - pad, scale);
    r->cell_h = r->icon_size + label_h + pad;
    r->rows = (list_h - row_gap) / (r->cell_h + row_gap);
    if (r->rows < DIALOG__GRID_MIN_ROWS) {
        int squeezed = (list_h - (DIALOG__GRID_MIN_ROWS + 1) * row_gap) / DIALOG__GRID_MIN_ROWS;
        int rows = squeezed - label_h - pad >= 16 ? DIALOG__GRID_MIN_ROWS : 1;
        int cell_h = rows == 1 ? list_h - 2 * row_gap : squeezed;
        if (cell_h < r->cell_h) {
            r->cell_h = cell_h > 1 ? cell_h : 1;
            int icon = dialog__grid_icon_size(r->cell_h - label_h - pad, scale);
            if (icon < r->icon_size) r->icon_size = icon;
        }
        r->rows = rows;
    }
    if (r->rows > r->total_rows) r->rows = r->total_rows;
    if (r->rows < 1) r->rows = 1;
    r->row_h = r->cell_h + row_gap;
    /* The rounding left over across, split between the sides. */
    r->left = (width - r->cols * r->cell_w - (r->cols - 1) * gap) / 2;
    r->top = list_h >= r->cell_h + 2 * row_gap ? row_gap : 0;
}

static dialog__choice_rows_t dialog__choice_rows(
    bool grid, bool labels, int columns, int total, int content_w, int list_h, int list_row_h, int scale
) {
    dialog__choice_rows_t r = {.grid = grid, .labels = labels, .cols = 1, .row_h = list_row_h, .scale = scale};
    int bar_w = (DIALOG__SCROLLBAR_W + DIALOG__SCROLLBAR_GAP) * scale;
    if (grid) {
        r.cols = columns > 0 ? columns : DIALOG__GRID_COLUMNS;
        /* Not set: more columns while each still has room for the biggest
         * icon, so cells on a wide screen stay about square. */
        int widest = (72 + DIALOG__GRID_ICON_PAD) * scale;
        while (columns <= 0 && (content_w - bar_w - (r.cols + 2) * DIALOG__GRID_GAP * scale) / (r.cols + 1) >= widest) {
            ++r.cols;
        }
        if (r.cols < 1) r.cols = 1;
        r.total_rows = (total + r.cols - 1) / r.cols;
        dialog__grid_fit(&r, content_w, list_h);
        /* Scrolling: the scrollbar takes its strip, which can change the cells. */
        if (r.total_rows > r.rows) dialog__grid_fit(&r, content_w - bar_w, list_h);
        return r;
    }
    r.rows = list_h / list_row_h;
    r.total_rows = total;
    if (r.rows < 1) r.rows = 1;
    r.width = r.total_rows > r.rows ? content_w - bar_w : content_w;
    r.cell_w = r.width;
    return r;
}

/* The choice under (x, y), or -1. In a grid, half the gap around each cell counts as the cell. */
static int dialog__choice_hit(
    const dialog__choice_rows_t *r, int first_row, int total, int list_y, int content_left, int x, int y
) {
    int row, col = 0;
    if (r->grid) {
        int gx = x - content_left - r->left + r->gap / 2;
        int gy = y - list_y - r->top + r->row_gap / 2;
        if (gx < 0 || gy < 0) return -1;
        row = gy / r->row_h;
        col = gx / (r->cell_w + r->gap);
    } else {
        if (y < list_y) return -1;
        row = (y - list_y) / r->row_h;
    }
    if (row >= r->rows || col >= r->cols) return -1;
    int index = (first_row + row) * r->cols + col;
    return index < total ? index : -1;
}

/* UP/DOWN in a grid: the same column a row up or down, wrapping around the
 * grid; past the end of the short last row, its last choice. */
static int dialog__grid_step(int selected, int delta, int cols, int total) {
    int total_rows = (total + cols - 1) / cols;
    int row = selected / cols;
    int col = selected % cols;
    int target_row = ((row + delta) % total_rows + total_rows) % total_rows;
    int row_start = target_row * cols;
    int row_len = total - row_start < cols ? total - row_start : cols;
    return col < row_len ? row_start + col : total - 1;
}

/* A label centred in `width` px from x; one that doesn't fit is drawn like a
 * list row's (cut with ">", scrolling while selected). */
static void dialog__gui_draw_centered_label(
    const char *label, int x, int y, int width, int text_size, bool selected, uint64_t selected_for_ms,
    bool *out_overflow
) {
    if (label == NULL || width <= 0) return;
    int text_w = (int)dialog__utf8_columns(label) * DIALOG__CHAR_W * text_size;
    if (text_w <= width) {
        display__set_cursor(x + (width - text_w) / 2, y);
        display__print(label);
        return;
    }
    dialog__gui_draw_row_label(label, x, y, width, text_size, selected, selected_for_ms, out_overflow);
}

/* One page of the grid: an icon tile per choice with its label under it, the
 * selected tile filled. Same `order`/overflow contract as the list. */
static void dialog__gui_choice_draw_grid(
    const bruce_dialog_choice_t *choices, const int *order, int total, int selected, int first_row,
    const dialog__choice_rows_t *r, int list_y, int content_left, int list_h,
    bruce_display_color_t background_color, bruce_display_color_t text_color, uint16_t border, uint64_t now,
    uint64_t selected_at, bool *out_selected_overflows
) {
    *out_selected_overflows = false;
    int scale = r->scale;
    int margin = DIALOG__MARGIN * scale;
    display__set_text_size(DIALOG__TEXT_SIZE * scale);
    display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
    int label_h = r->labels ? (DIALOG__CHAR_H + DIALOG__GRID_LABEL_GAP) * scale : 0;
    for (int row = 0; row < r->rows; ++row) {
        for (int col = 0; col < r->cols; ++col) {
            int i = (first_row + row) * r->cols + col;
            if (i >= total) break;
            int index = order != NULL ? order[i] : i;
            int cell_x = content_left + r->left + col * (r->cell_w + r->gap);
            int cell_y = list_y + r->top + row * r->row_h;
            bool is_selected = i == selected;
            /* The fill covers the whole cell, icon and label together. */
            if (is_selected) {
                display__fill_round_rect(
                    cell_x, cell_y, r->cell_w, r->cell_h, DIALOG__WINDOW_RADIUS * scale, text_color
                );
            }
            bruce_display_color_t color = is_selected ? background_color : text_color;
            /* The icon and its label centred in the cell together. */
            int icon_top = cell_y + (r->cell_h - r->icon_size - label_h) / 2;
            const bruce_icon_t *icon = icon__get(choices[index].icon_name);
            if (icon != NULL) {
                display__draw_bitmap_scaled(
                    cell_x + (r->cell_w - r->icon_size) / 2, icon_top, icon->bits, icon->width, icon->height,
                    r->icon_size, r->icon_size, color
                );
            }
            if (r->labels) {
                display__set_text_color(color);
                dialog__gui_draw_centered_label(
                    choices[index].label, cell_x + 2 * margin, icon_top + r->icon_size + DIALOG__GRID_LABEL_GAP * scale,
                    r->cell_w - 4 * margin, DIALOG__TEXT_SIZE * scale, is_selected, now - selected_at,
                    is_selected ? out_selected_overflows : NULL
                );
            }
        }
    }
    if (r->total_rows > r->rows) {
        dialog__gui_draw_scrollbar(
            content_left + r->width + DIALOG__SCROLLBAR_GAP * scale, list_y, list_h, first_row, r->rows,
            r->total_rows, border, text_color, scale
        );
    }
}

/* -------------------------------------------------------------------------- */
/* Search                                                                     */
/* -------------------------------------------------------------------------- */

static bool dialog__contains_ci(const char *haystack, const char *needle) {
    if (needle == NULL || needle[0] == '\0') return true;
    if (haystack == NULL) return false;
    size_t haystack_len = strlen(haystack);
    size_t needle_len = strlen(needle);
    if (needle_len > haystack_len) return false;
    for (size_t i = 0; i + needle_len <= haystack_len; ++i) {
        size_t j = 0;
        while (j < needle_len && tolower((unsigned char)haystack[i + j]) == tolower((unsigned char)needle[j])) j++;
        if (j == needle_len) return true;
    }
    return false;
}

/* Rebuilds `order` (indices into `choices`) to the entries whose label
 * contains `query`, ignoring case. Returns the new count. */
static int dialog__gui_choice_filter(
    const bruce_dialog_choice_t *choices, size_t choice_count, const char *query, int *order
) {
    int count = 0;
    for (size_t i = 0; i < choice_count; ++i) {
        if (dialog__contains_ci(choices[i].label, query)) order[count++] = (int)i;
    }
    return count;
}

/* -------------------------------------------------------------------------- */
/* Choice dialog                                                              */
/* -------------------------------------------------------------------------- */

/* A quarter-screen preview tile gets a bare list: a one-line title over small rows, no chrome. */
static bool dialog__gui_compact(int w, int h) {
    return w * h * 4 < display__screen_width() * display__screen_height();
}

/* A desktop's window has a frame, and the desktop a clock: the system window's would be a second one. */
static bool dialog__framed(void) { return s_window_renderer_set && !display__shows_windows(process__current_id()); }

bruce_result_t dialog__draw_window(bruce_dialog_window_area_t *out_area) {
    if (out_area == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    int w = display__width();
    int h = display__height();
    *out_area = (bruce_dialog_window_area_t){.width = w, .height = h};
    if (!dialog__framed()) {
        uint16_t pri, sec, bg, surface, text, muted, border, success, warning, error;
        dialog__get_colors(&pri, &sec, &bg, &surface, &text, &muted, &border, &success, &warning, &error);
        return display__fill_screen(bg);
    }
    const bruce_dialog_window_renderer_t *r = &s_window_renderer;
    if (dialog__gui_compact(w, h)) {
        out_area->y = r->compact_padding_top;
        out_area->height = h - r->compact_padding_top;
    } else {
        int scale = dialog__ui_scale();
        out_area->x = r->padding_left * scale;
        out_area->y = r->padding_top * scale;
        out_area->width = w - (r->padding_left + r->padding_right) * scale;
        out_area->height = h - (r->padding_top + r->padding_bottom) * scale;
    }
    if (r->draw_border != NULL) r->draw_border(s_window_renderer_context);
    if (r->draw_status != NULL) {
        r->draw_status(s_window_renderer_context);
        out_area->refresh_interval_ms = r->status_refresh_interval_ms;
    }
    return BRUCE_OK;
}

/* Changes when a label does: a window's status hook may re-resolve them
 * (the launcher's toggles), and only then does the list need redrawing. */
static uintptr_t dialog__choice_labels_key(const bruce_dialog_choice_t *choices, size_t choice_count) {
    uintptr_t key = 0;
    for (size_t i = 0; i < choice_count; ++i) key = key * 31u + (uintptr_t)choices[i].label;
    return key;
}

/* Keys that move or pick: with the selection hidden (touch), the first one only shows it. */
static bool dialog__is_navigation(int32_t code) {
    switch (code) {
        case BRUCE_INPUT_CODE_UP:
        case BRUCE_INPUT_CODE_DOWN:
        case BRUCE_INPUT_CODE_LEFT:
        case BRUCE_INPUT_CODE_RIGHT:
        case BRUCE_INPUT_CODE_PREV:
        case BRUCE_INPUT_CODE_NEXT:
        case BRUCE_INPUT_CODE_SELECT:
        case BRUCE_INPUT_CODE_BUTTON_A:
        case '\r': return true;
        default: return false;
    }
}

/* dialog__gui_reorder()'s state inside dialog__gui_choice_run(): rows at
 * positions >= `first` can be picked up and moved; `grab` is the picked-up
 * row's position, -1 for none. `order` maps positions to choices. */
typedef struct {
    int *order;
    int first;
    int grab;
    int selected;
} dialog__reorder_t;

/* Halfway between two RGB565 colors. */
static uint16_t dialog__mix_half(uint16_t a, uint16_t b) {
    unsigned r = (((a >> 11) & 0x1f) + ((b >> 11) & 0x1f)) / 2;
    unsigned g = (((a >> 5) & 0x3f) + ((b >> 5) & 0x3f)) / 2;
    unsigned bl = ((a & 0x1f) + (b & 0x1f)) / 2;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

/* Moves the row at position `from` to `to`, shifting the rows between. */
static void dialog__reorder_move(int *order, int from, int to) {
    int moved = order[from];
    if (from < to) memmove(&order[from], &order[from + 1], (size_t)(to - from) * sizeof(*order));
    else memmove(&order[to + 1], &order[to], (size_t)(from - to) * sizeof(*order));
    order[to] = moved;
}

static bruce_result_t dialog__gui_choice_run(
    const char *title, const char *message, const bruce_dialog_choice_t *choices, size_t choice_count,
    size_t *out_selected, const bruce_dialog_options_t *options, dialog__reorder_t *reorder
) {
    static const bruce_dialog_options_t s_no_options = {0};
    const bruce_dialog_options_t *o = options != NULL ? options : &s_no_options;
    const bruce_dialog_window_renderer_t *wr = &s_window_renderer;
    int w = display__width();
    int h = display__height();
    bool compact = dialog__gui_compact(w, h);
    bool window = o->style == BRUCE_DIALOG_STYLE_WINDOW && s_window_renderer_set;
    bool framed = window && dialog__framed(); /* Otherwise only its content, up to the edges. */
    /* A quarter-screen preview tile stays at 1x: it shows the layout, not readable text. */
    int scale = compact ? 1 : dialog__ui_scale();
    int margin = DIALOG__MARGIN * scale;
    int small_text = DIALOG__TEXT_SIZE * scale;
    int char_h = DIALOG__CHAR_H * scale;

    /* The viewport (inside any padding) and the content (inside a popup's panel). */
    int pad_left = 0, pad_top = 0, pad_right = 0, pad_bottom = 0;
    bool panel = false;
    bool bars = false; /* A title bar on top and a footer bar below. */
    int text_size;
    if (window) {
        if (framed && compact) {
            pad_top = wr->compact_padding_top;
        } else if (framed) {
            pad_left = wr->padding_left * scale;
            pad_top = wr->padding_top * scale;
            pad_right = wr->padding_right * scale;
            pad_bottom = wr->padding_bottom * scale;
        }
        text_size = !compact && wr->text_size > 0 ? wr->text_size * scale : 1;
    } else if (compact || o->style != BRUCE_DIALOG_STYLE_POPUP) {
        bars = true;
        text_size = compact ? 1 : dialog__default_list_text_size();
    } else {
        pad_top = pad_bottom = DIALOG__POPUP_PAD_Y * scale;
        pad_left = pad_right = DIALOG__POPUP_PAD_X * scale;
        panel = true;
        text_size = DIALOG__POPUP_TEXT_SIZE * scale;
    }
    int left = pad_left;
    int top = pad_top;
    int bottom = h - pad_bottom;
    int viewport_w = w - pad_left - pad_right;
    int viewport_h = h - pad_top - pad_bottom;
    int inset = panel ? DIALOG__WINDOW_INSET * scale : 0;
    int content_left = left + inset;
    int content_top = top + inset;
    int content_w = viewport_w - 2 * inset;
    int content_h = viewport_h - 2 * inset;
    if (content_w <= 0 || content_h <= 0) { return BRUCE_ERR_INVALID_ARGUMENT; }

    bool search = o->query != NULL && reorder == NULL;
    bool grid = o->layout == BRUCE_DIALOG_LAYOUT_GRID && !compact && reorder == NULL;
    bool has_title = title != NULL && title[0] != '\0';
    /* With touch or a mouse a tap picks a choice, a drag scrolls, and the
     * selection only shows once a navigation key is used. Rows are
     * finger-sized on a touchscreen only, and not in a preview tile. */
    bool touch = input__has_touch();
    int list_row_h = DIALOG__CHAR_H * text_size + 2 * scale;
    if (input__has_touchscreen() && !compact && list_row_h < DIALOG__TOUCH_ROW_H * scale) list_row_h = DIALOG__TOUCH_ROW_H * scale;
    int title_h = bars || has_title ? char_h + 4 * scale : 0;
    int footer_h = bars && !compact ? char_h + 4 * scale : 0;
    int message_h = search                                                  ? char_h + 4 * scale
                    : !compact && message != NULL && message[0] != '\0' ? char_h + 2 * scale
                                                                            : 0;
    if (grid) { /* Too small for its icons, e.g. in a small window: a list. */
        int grid_h = content_h - title_h - message_h - footer_h - (o->grid_hide_labels ? char_h + 4 * scale : 0);
        dialog__choice_rows_t fit = dialog__choice_rows(
            true, !o->grid_hide_labels, o->grid_columns, (int)choice_count, content_w, grid_h, list_row_h, scale
        );
        int min_rows = fit.total_rows < DIALOG__GRID_MIN_ROWS ? fit.total_rows : DIALOG__GRID_MIN_ROWS;
        grid = fit.icon_size >= DIALOG__GRID_MIN_ICON * scale && fit.rows >= min_rows;
    }
    /* Under a title bar, so a selected first row doesn't fuse with it. */
    int list_gap = bars && !compact && title_h > 0 && !grid ? DIALOG__LIST_GAP * scale : 0; /* A grid has its own. */
    /* Hidden grid labels: the selected one's, once, under the grid. */
    int name_h = grid && o->grid_hide_labels ? char_h + 4 * scale : 0;
    int list_h = content_h - title_h - message_h - footer_h - list_gap - name_h;
    if (list_h < list_row_h) { return BRUCE_ERR_INVALID_ARGUMENT; }
    int list_y = content_top + title_h + message_h + list_gap;

    uint16_t pri, sec, bg, surface, text, text_muted, border, success, warning, error;
    dialog__get_colors(&pri, &sec, &bg, &surface, &text, &text_muted, &border, &success, &warning, &error);
    (void)success;
    (void)warning;
    (void)error;
    /* What body text sits on: the panel's surface, or the background. */
    bruce_display_color_t fill = panel ? surface : bg;
    uint32_t refresh_interval_ms = framed && wr->draw_status != NULL ? wr->status_refresh_interval_ms : 0;

    size_t query_len = 0;
    int *order = reorder != NULL ? reorder->order : NULL;
    if (search) {
        o->query[o->query_size - 1] = '\0';
        query_len = strlen(o->query);
        order = (int *)malloc(choice_count * sizeof(int));
        if (order == NULL) { return BRUCE_ERR_NO_MEMORY; }
    }
    int total = search ? dialog__gui_choice_filter(choices, choice_count, o->query, order) : (int)choice_count;
    int selected = reorder != NULL                         ? reorder->selected
                   : !search && *out_selected < choice_count ? (int)*out_selected
                                                             : 0;
    int grab = reorder != NULL ? reorder->grab : -1;
    dialog__choice_rows_t rows =
        dialog__choice_rows(grid, !o->grid_hide_labels, o->grid_columns, total, content_w, list_h, list_row_h, scale);
    int first_row = 0;

    bool show_selection = !touch || compact || reorder != NULL;
    int touch_y = -1, touch_first_row = 0, touch_index = -1;
    uint64_t touch_at = 0;
    bool touch_dragged = false;
    bool tap_pending = false;
    bool redraw = true;
    bool border_drawn = false;
    uint64_t rendered_at = 0;
    uint64_t selected_at = runtime__now();
    uint64_t next_poll_at = selected_at;
    bool selected_label_overflows = false;
    if (o->long_press && o->out_long_press != NULL) { *o->out_long_press = false; }
    bruce_result_t result = BRUCE_OK;

    /* Drops whatever's still queued (typically the press that opened this
     * screen) so it can't pick something before the user has seen it - e.g.
     * a permission prompt auto-confirming "Allow" on the press that launched
     * the requesting app. See bruce_dialog_options_t.keep_input. */
    if (!o->keep_input) { (void)input__flush(); }
    for (;;) {
        uint64_t now = runtime__now();
        if (o->poll != NULL && now >= next_poll_at) {
            bool complete = false;
            bruce_result_t poll_result = o->poll(o->poll_context, &complete);
            if (poll_result != BRUCE_OK) {
                result = poll_result;
                break;
            }
            if (complete) {
                *o->out_poll_complete = true;
                break;
            }
            next_poll_at = runtime__now() + o->poll_interval_ms;
        }
        /* The status bar's timer (clock, battery): redraw and send only that strip
         * above the window; the whole screen at once stutters the pointer and
         * touch on a large display. */
        if (refresh_interval_ms > 0 && now - rendered_at >= refresh_interval_ms && !redraw && border_drawn &&
            top > 0) {
            bruce_result_t frame_result = display__begin_frame();
            if (frame_result != BRUCE_OK) {
                result = frame_result == BRUCE_ERR_NOT_FOREGROUND ? BRUCE_ERR_CANCELLED : frame_result;
                break;
            }
            uintptr_t labels = dialog__choice_labels_key(choices, choice_count);
            wr->draw_status(s_window_renderer_context);
            redraw = dialog__choice_labels_key(choices, choice_count) != labels;
            frame_result = display__present_rect(0, 0, (int16_t)display__width(), (int16_t)top);
            if (frame_result != BRUCE_OK) {
                result = frame_result == BRUCE_ERR_NOT_FOREGROUND ? BRUCE_ERR_CANCELLED : frame_result;
                break;
            }
            rendered_at = runtime__now();
        }
        if (selected_label_overflows && now - rendered_at >= DIALOG__MARQUEE_STEP_MS) redraw = true;

        if (redraw) {
            bruce_result_t frame_result = display__begin_frame();
            if (frame_result != BRUCE_OK) {
                result = frame_result == BRUCE_ERR_NOT_FOREGROUND ? BRUCE_ERR_CANCELLED : frame_result;
                break;
            }
            int selected_row = selected / rows.cols;
            if (selected_row < first_row) {
                first_row = selected_row;
            } else if (selected_row >= first_row + rows.rows) {
                first_row = selected_row - rows.rows + 1;
            }

            if (framed && !border_drawn) {
                if (wr->draw_border != NULL) wr->draw_border(s_window_renderer_context);
                border_drawn = true;
            }
            if (panel) {
                display__fill_round_rect(left, top, viewport_w, viewport_h, DIALOG__WINDOW_RADIUS * scale, surface);
                display__draw_round_rect(left, top, viewport_w, viewport_h, DIALOG__WINDOW_RADIUS * scale, border);
            } else {
                display__fill_rect(left, top, viewport_w, viewport_h, bg);
            }

            if (title_h > 0) {
                /* On a title bar filled with pri, the readable-over-accent color. */
                if (bars) display__fill_rect(left, top, viewport_w, title_h, pri);
                display__set_text_color(bars ? config__high_contrast_text_on(pri) : pri);
                display__set_text_size(small_text);
                display__set_text_bg_color(bars ? pri : fill);
                display__set_cursor(content_left + margin, content_top + margin);
                display__print(has_title ? title : "");
            }

            if (message_h > 0) {
                display__set_text_color(pri);
                display__set_text_size(small_text);
                display__set_text_bg_color(fill);
                display__set_cursor(content_left + margin, content_top + title_h + scale);
                if (search) {
                    display__print(o->query_prompt != NULL ? o->query_prompt : "Find: ");
                    display__print(o->query);
                    display__print("_");
                } else {
                    display__print(message);
                }
            }

            int shown = show_selection ? selected : -1;
            if (total == 0) {
                display__set_text_color(text_muted);
                display__set_text_size(small_text);
                display__set_text_bg_color(fill);
                const char *empty_label = "No matches";
                int text_w = (int)strlen(empty_label) * DIALOG__CHAR_W * scale;
                display__set_cursor(content_left + (content_w - text_w) / 2, list_y + list_h / 2);
                display__print(empty_label);
                selected_label_overflows = false;
            } else if (grid) {
                dialog__gui_choice_draw_grid(
                    choices, order, total, shown, first_row, &rows, list_y, content_left, list_h, bg, pri, border,
                    now, selected_at, &selected_label_overflows
                );
                if (name_h > 0 && shown >= 0) {
                    bool name_overflows = false;
                    display__set_text_color(pri);
                    display__set_text_size(small_text);
                    dialog__gui_draw_centered_label(
                        choices[order != NULL ? order[shown] : shown].label, content_left + margin,
                        list_y + list_h + 2 * scale, content_w - 2 * margin, small_text, true, now - selected_at,
                        &name_overflows
                    );
                    selected_label_overflows = selected_label_overflows || name_overflows;
                }
            } else {
                /* A picked-up row: the highlight dimmed halfway to the background. */
                bool grabbed = grab >= 0 && grab == shown;
                uint16_t row_fill = grabbed ? dialog__mix_half(pri, bg) : pri;
                dialog__gui_choice_draw_list(
                    choices, order, total, shown, first_row, rows.rows, list_y, content_left, content_w, rows.row_h,
                    list_h, text_size, scale, bg, pri, row_fill, grabbed ? config__high_contrast_text_on(row_fill) : bg,
                    border, now, selected_at, &selected_label_overflows
                );
            }

            if (footer_h > 0) {
                display__fill_rect(left, bottom - footer_h, viewport_w, footer_h, sec);
                if (o->footer != NULL && o->footer[0] != '\0') {
                    display__set_text_color(text);
                    display__set_text_size(small_text);
                    display__set_text_bg_color(sec);
                    display__draw_right_string(o->footer, left + viewport_w - margin, bottom - footer_h + margin);
                }
            }
            if (framed && wr->draw_status != NULL) wr->draw_status(s_window_renderer_context);
            frame_result = display__present();
            if (frame_result != BRUCE_OK) {
                result = frame_result == BRUCE_ERR_NOT_FOREGROUND ? BRUCE_ERR_CANCELLED : frame_result;
                break;
            }
            rendered_at = runtime__now();
            redraw = false;
        }
        if (tap_pending) {
            (void)runtime__delay(DIALOG__TAP_FLASH_MS);
            break;
        }

        /* A choice held still long enough is a long press, reported while still held. */
        bool holding = o->long_press && touch_index >= 0 && !touch_dragged;
        if (holding && runtime__now() - touch_at >= DIALOG__LONG_PRESS_MS) {
            if (o->out_long_press != NULL) *o->out_long_press = true;
            selected = touch_index;
            break;
        }

        uint32_t input_timeout_ms = holding ? 20 : 100;
        if (o->poll != NULL) {
            now = runtime__now();
            uint64_t until_poll = next_poll_at > now ? next_poll_at - now : 0;
            if (until_poll < input_timeout_ms) { input_timeout_ms = (uint32_t)until_poll; }
        }
        bruce_input_event_t ev;
        bruce_result_t input_result = input__read(&ev, input_timeout_ms);
        if (input_result == BRUCE_ERR_NOT_FOREGROUND) {
            result = BRUCE_ERR_CANCELLED;
            break;
        }
        if (input_result != BRUCE_OK) continue;

        if (ev.type == BRUCE_INPUT_TOUCH) {
            if (!touch || total == 0) continue;
            if (ev.action == BRUCE_INPUT_PRESS) {
                /* The choice under the finger lights up while it is held. */
                int index = dialog__choice_hit(&rows, first_row, total, list_y, content_left, ev.x, ev.y);
                touch_y = ev.y;
                /* A negative scroll origin means this touch started on the picked-up row. */
                touch_first_row = reorder != NULL && index >= reorder->first && index == grab ? -1 : first_row;
                touch_dragged = false;
                touch_index = index;
                touch_at = runtime__now();
                if (index >= 0) selected = index;
                show_selection = index >= 0;
                redraw = true;
            } else if (ev.action == BRUCE_INPUT_CHANGE && touch_y >= 0) {
                if (touch_first_row < 0) {
                    int target = dialog__choice_hit(&rows, first_row, total, list_y, content_left, ev.x, ev.y);
                    if (target >= reorder->first && target != grab) {
                        touch_dragged = true;
                        dialog__reorder_move(order, grab, target);
                        selected = grab = target;
                        redraw = true;
                    }
                    continue;
                }
                int moved_rows = (touch_y - (int)ev.y) / rows.row_h;
                if (moved_rows != 0 && !touch_dragged) {
                    touch_dragged = true;
                    show_selection = false; /* Scrolling, not picking. */
                    redraw = true;
                }
                int max_first = rows.total_rows - rows.rows;
                int first = touch_first_row + moved_rows;
                if (first > max_first) first = max_first;
                if (first < 0) first = 0;
                if (first != first_row) {
                    first_row = first;
                    /* Keep the (hidden) selection on screen, or the redraw scrolls back to it. */
                    int lowest = first_row * rows.cols;
                    int highest = (first_row + rows.rows) * rows.cols - 1;
                    if (highest >= total) highest = total - 1;
                    if (selected < lowest) selected = lowest;
                    if (selected > highest) selected = highest;
                    redraw = true;
                }
            } else if (ev.action == BRUCE_INPUT_RELEASE && touch_y >= 0) {
                touch_y = -1;
                if (touch_dragged && touch_first_row < 0) {
                    grab = -1;
                    redraw = true;
                } else if (!touch_dragged && touch_index >= 0 && reorder != NULL && touch_index >= reorder->first) {
                    /* Reorder: a tap picks a row up, or drops the picked-up one here. */
                    if (grab >= 0 && grab != touch_index) {
                        dialog__reorder_move(order, grab, touch_index);
                        grab = -1;
                    } else {
                        grab = grab == touch_index ? -1 : touch_index;
                    }
                    selected = touch_index;
                    redraw = true;
                } else if (!touch_dragged && touch_index >= 0) {
                    selected = touch_index;
                    tap_pending = true; /* Already highlighted: return it. */
                }
                touch_index = -1;
            }
            continue;
        }
        if (ev.action != BRUCE_INPUT_PRESS) continue;

        if (!show_selection && dialog__is_navigation(ev.code)) {
            show_selection = true;
            redraw = true;
            continue;
        }

        int previous_selected = selected;
        bool query_changed = false;
        bool done = false;
        bool printable = ev.type == BRUCE_INPUT_KEY && ev.code >= 0x20 && ev.code <= 0x7e;
        /* Typing into a search: every printable key but the ones that move
         * through the list (UP/DOWN) or leave it (BACK) share codes with. */
        bool typed = search && printable && ev.code != BRUCE_INPUT_CODE_UP && ev.code != BRUCE_INPUT_CODE_DOWN &&
                     ev.code != BRUCE_INPUT_CODE_BACK;
        if (typed) {
            if (query_len + 1 < o->query_size) {
                o->query[query_len++] = (char)ev.code;
                o->query[query_len] = '\0';
                query_changed = true;
            }
        } else {
            switch (ev.code) {
                case BRUCE_INPUT_CODE_UP:
                case BRUCE_INPUT_CODE_PREV:
                    if (total == 0) break;
                    if (grab >= 0) { /* Reorder: move the picked-up row instead. */
                        if (grab > reorder->first) {
                            dialog__reorder_move(order, grab, grab - 1);
                            selected = --grab;
                            redraw = true;
                        }
                    } else if (grid && ev.code == BRUCE_INPUT_CODE_UP) {
                        selected = dialog__grid_step(selected, -1, rows.cols, total);
                    } else {
                        selected = selected > 0 ? selected - 1 : total - 1;
                    }
                    break;
                case BRUCE_INPUT_CODE_DOWN:
                case BRUCE_INPUT_CODE_NEXT:
                    if (total == 0) break;
                    if (grab >= 0) {
                        if (grab + 1 < total) {
                            dialog__reorder_move(order, grab, grab + 1);
                            selected = ++grab;
                            redraw = true;
                        }
                    } else if (grid && ev.code == BRUCE_INPUT_CODE_DOWN) {
                        selected = dialog__grid_step(selected, 1, rows.cols, total);
                    } else {
                        selected = selected + 1 < total ? selected + 1 : 0;
                    }
                    break;
                case BRUCE_INPUT_CODE_LEFT:
                    if (total == 0 || grab >= 0) break;
                    if (grid) {
                        selected = selected > 0 ? selected - 1 : total - 1;
                    } else {
                        selected = selected > rows.rows ? selected - rows.rows : 0; /* A page up. */
                    }
                    break;
                case BRUCE_INPUT_CODE_RIGHT:
                    if (total == 0 || grab >= 0) break;
                    if (grid) {
                        selected = selected + 1 < total ? selected + 1 : 0;
                    } else {
                        selected = selected + rows.rows < total ? selected + rows.rows : total - 1; /* A page down. */
                    }
                    break;
                case BRUCE_INPUT_CODE_SELECT:
                case BRUCE_INPUT_CODE_BUTTON_A:
                    if (total == 0) break;
                    if (reorder != NULL && selected >= reorder->first) {
                        /* Reorder: pick the row up, or put the picked-up one down. */
                        grab = grab >= 0 ? -1 : selected;
                        redraw = true;
                        break;
                    }
                    if (o->long_press) {
                        bool is_long_press = input__wait_long_press(&ev, DIALOG__LONG_PRESS_MS);
                        if (o->out_long_press != NULL) { *o->out_long_press = is_long_press; }
                    }
                    done = true;
                    break;
                case '\r':
                    if (reorder != NULL && selected >= reorder->first) {
                        grab = grab >= 0 ? -1 : selected;
                        redraw = true;
                        break;
                    }
                    done = total > 0;
                    break;
                case BRUCE_INPUT_CODE_BACK:
                case BRUCE_INPUT_CODE_BUTTON_B:
                    result = BRUCE_ERR_CANCELLED;
                    done = true;
                    break;
                case '\b':
                case 0x7f:
                case BRUCE_INPUT_CODE_DELETE:
                    if (search && query_len > 0) {
                        o->query[--query_len] = '\0';
                        query_changed = true;
                    }
                    break;
                default:
                    if (printable && o->out_key != NULL) {
                        *o->out_key = ev.code;
                        done = true;
                    }
                    break;
            }
        }
        if (done) break;

        if (query_changed) {
            total = dialog__gui_choice_filter(choices, choice_count, o->query, order);
            rows = dialog__choice_rows(
                grid, !o->grid_hide_labels, o->grid_columns, total, content_w, list_h, list_row_h, scale
            );
            selected = 0;
            first_row = 0;
            redraw = true;
            selected_at = runtime__now();
        } else if (selected != previous_selected) {
            redraw = true;
            selected_at = runtime__now();
        }
    }
    /* Also on a cancel: the caller can redraw with the same choice highlighted. */
    if (total > 0) *out_selected = (size_t)(order != NULL ? order[selected] : selected);
    if (search) free(order);
    if (reorder != NULL) {
        reorder->selected = selected;
        reorder->grab = grab;
    }
    return result;
}

bruce_result_t dialog__gui_choice(
    const char *title, const char *message, const bruce_dialog_choice_t *choices, size_t choice_count,
    size_t *out_selected, const bruce_dialog_options_t *options
) {
    return dialog__gui_choice_run(title, message, choices, choice_count, out_selected, options, NULL);
}

bruce_result_t dialog__gui_reorder(
    const char *title, const bruce_dialog_choice_t *choices, size_t choice_count, size_t *order, size_t picked_up,
    const bruce_dialog_options_t *options
) {
    /* Row 0 is "Save"; choice i is row i + 1. */
    bruce_dialog_choice_t *rows = (bruce_dialog_choice_t *)malloc((choice_count + 1) * sizeof(*rows));
    int *positions = (int *)malloc((choice_count + 1) * sizeof(*positions));
    if (rows == NULL || positions == NULL) {
        free(rows);
        free(positions);
        return BRUCE_ERR_NO_MEMORY;
    }
    rows[0] = (bruce_dialog_choice_t){.label = "Save", .value = "save"};
    positions[0] = 0;
    dialog__reorder_t state = {.order = positions, .first = 1, .grab = -1, .selected = 1};
    for (size_t i = 0; i < choice_count; ++i) {
        rows[i + 1] = choices[i];
        positions[i + 1] = (int)order[i] + 1;
        if (order[i] == picked_up) state.grab = state.selected = (int)i + 1;
    }

    size_t selected = 0;
    bruce_result_t result =
        dialog__gui_choice_run(title, NULL, rows, choice_count + 1, &selected, options, &state);
    if (result == BRUCE_OK && selected == 0) {
        for (size_t i = 0; i < choice_count; ++i) order[i] = (size_t)(positions[i + 1] - 1);
    }
    free(rows);
    free(positions);
    return result;
}
