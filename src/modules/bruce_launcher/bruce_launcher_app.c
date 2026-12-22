#include "bruce_launcher_app.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bruce_launcher_config.h"
#include "bruce_launcher_icons.h"
#include "bruce_launcher_menu.h"
#include "bruce_launcher_menu_editor.h"
#include "core_sdk/launcher.h"
#include "core_sdk/app_runner.h"
#include "core_sdk/clock.h"
#include "core_sdk/config.h"
#include "core_sdk/device.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/ext_mem_loader.h"
#include "core_sdk/input.h"
#include "core_sdk/memory.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/status_icon.h"
#include "core_sdk/stdio.h"

/* MainMenu visual-style constants. */
#define BRUCE_LAUNCHER_BORDER_PAD 5
#define BRUCE_LAUNCHER_STATUS_H 25
#define BRUCE_LAUNCHER_FONT_SMALL 1
#define BRUCE_LAUNCHER_FONT_MEDIUM 2
#define BRUCE_LAUNCHER_FONT_ADVANCE 6
#define BRUCE_LAUNCHER_HOLD_MS 500u
#define BRUCE_LAUNCHER_SLIDE_DURATION_MS 160
#define BRUCE_LAUNCHER_EASING_SCALE 1000
#define BRUCE_LAUNCHER_STATUS_REFRESH_MS 1000
#define BRUCE_LAUNCHER_STATUS_TEXT_Y 11
#define BRUCE_LAUNCHER_STATUS_CORNER_INSET 6
#define BRUCE_LAUNCHER_BACKGROUND_WAIT_MS 1000
/* Header height of the compact view shown in a quarter-screen preview tile. */
#define BRUCE_LAUNCHER_COMPACT_HEADER_H 12
/* Command palette: every command in the tree, flattened, capped well above
 * any realistic config (root + submenus stay well under this even at
 * BRUCE_LAUNCHER_MAX_ENTRIES per level a few levels deep). */
#define BRUCE_LAUNCHER_PALETTE_MAX_ITEMS 160
#define BRUCE_LAUNCHER_PALETTE_QUERY_MAX 40
/* "Network > WiFi > Wifi Atks > Target Atks" -- a full breadcrumb through a few
 * nesting levels -- comfortably, with room to spare. */
#define BRUCE_LAUNCHER_PALETTE_LABEL_MAX 96

/* Theme colors cached from bruce.conf. */
typedef struct {
    uint16_t pri;
    uint16_t sec;
    uint16_t bg;
    uint16_t text_muted;
} bruce_launcher_theme_t;

/* -------------------------------------------------------------------------- */
/* Visual style                                                               */
/* -------------------------------------------------------------------------- */

static void bruce_launcher__get_theme(bruce_launcher_theme_t *theme) {
    theme->pri = config__get_color_primary();
    theme->sec = config__get_color_secondary();
    theme->bg = config__get_color_background();
    theme->text_muted = config__get_color_text_muted();
}

/* display__ui_scale(): the launcher's own screens multiply every size by
 * it, as Core's dialogs do; a preview tile stays at 1x. */
static bool bruce_launcher__compact(void);
static int bruce_launcher__scale(void) { return bruce_launcher__compact() ? 1 : display__ui_scale(); }

/* At a UI scale of 1: the window renderer's text size, which dialogs scale. */
static int bruce_launcher__submenu_font_size(void) {
    return display__width() / display__ui_scale() >= 200 ? BRUCE_LAUNCHER_FONT_MEDIUM : BRUCE_LAUNCHER_FONT_SMALL;
}

/* A quarter-screen preview tile is too small for the status bar and icons, so it gets a compact view. */
static bool bruce_launcher__compact(void) {
    return display__width() * display__height() * 4 < display__screen_width() * display__screen_height();
}

/* E-paper shows no seconds: each change would cost a screen refresh. */
static void bruce_launcher__format_clock(char *out, size_t size) {
    bool seconds = !display__is_epaper();
    snprintf(out, size, seconds ? "--:--:--" : "--:--");
    bruce_clock_datetime_t time;
    if (clock__get_local(&time) != BRUCE_OK) return;
    int hour = time.hour;
    if (!config__get_time_clock24hr()) {
        hour %= 12;
        if (hour == 0) hour = 12;
    }
    if (seconds) snprintf(out, size, "%02d:%02d:%02d", hour, time.minute, time.second);
    else snprintf(out, size, "%02d:%02d", hour, time.minute);
}

#define BRUCE_LAUNCHER_BATTERY_W 17
#define BRUCE_LAUNCHER_BATTERY_H 9
#define BRUCE_LAUNCHER_BATTERY_LOW 15
/* Bruce's font draws digits on rows 2-8 of a line. */
#define BRUCE_LAUNCHER_DIGIT_TOP 2
#define BRUCE_LAUNCHER_DIGIT_H 7

/* A lightning bolt as tall as the digits, 5 x 7, MSB first. */
static const uint8_t s_bruce_launcher_bolt[BRUCE_LAUNCHER_DIGIT_H] = {0x18, 0x30, 0x60, 0xF8, 0x30, 0x60, 0xC0};

/* "[bolt] 85% [battery]" ending at `right`, centred on the digits of a text
 * line drawn at `text_y`; the bolt while external power is connected, the
 * error color when low. Returns the left edge. */
static int bruce_launcher__draw_battery(
    const bruce_launcher_theme_t *theme, int right, int text_y, bool with_icon, int s
) {
    int battery = device__get_battery();
    if (battery < 0) return right;
    bool charging = device__is_charging();
    uint16_t color = !charging && battery <= BRUCE_LAUNCHER_BATTERY_LOW ? config__get_color_error() : theme->pri;
    int digits_y = text_y + BRUCE_LAUNCHER_DIGIT_TOP * s;
    int x = right;
    if (with_icon) {
        int battery_w = BRUCE_LAUNCHER_BATTERY_W * s, battery_h = BRUCE_LAUNCHER_BATTERY_H * s;
        int body_y = digits_y - (battery_h - BRUCE_LAUNCHER_DIGIT_H * s) / 2;
        x -= 2 * s;
        display__fill_rect((int16_t)x, (int16_t)(body_y + 3 * s), 2 * s, battery_h - 6 * s, color);
        x -= battery_w;
        for (int i = 0; i < s; ++i) {
            display__draw_round_rect(
                (int16_t)(x + i), (int16_t)(body_y + i), battery_w - 2 * i, battery_h - 2 * i, 2 * s - i, color
            );
        }
        int inner = battery_w - 4 * s;
        int fill = (battery * inner + 50) / 100;
        if (battery > 0 && fill == 0) fill = s;
        if (fill > 0)
            display__fill_rect((int16_t)(x + 2 * s), (int16_t)(body_y + 2 * s), (int16_t)fill, battery_h - 4 * s, color);
        x -= 3 * s;
    }
    char text[16];
    snprintf(text, sizeof(text), "%d%%", battery);
    x -= (int)strlen(text) * BRUCE_LAUNCHER_FONT_ADVANCE * s;
    display__set_text_color(color);
    display__set_cursor((int16_t)x, (int16_t)text_y);
    display__print(text);
    display__set_text_color(theme->pri);
    if (charging) {
        x -= (2 + 5) * s;
        display__draw_bitmap_scaled(
            (int16_t)x, (int16_t)digits_y, s_bruce_launcher_bolt, 5, BRUCE_LAUNCHER_DIGIT_H, 5 * s,
            BRUCE_LAUNCHER_DIGIT_H * s, color
        );
    }
    return x;
}

static void bruce_launcher__draw_compact_status(const bruce_launcher_theme_t *theme) {
    int w = display__width();
    display__fill_rect(0, 0, (int16_t)w, BRUCE_LAUNCHER_COMPACT_HEADER_H, theme->bg);
    display__set_text_color(theme->pri);
    display__set_text_bg_color(theme->bg);
    display__set_text_size(BRUCE_LAUNCHER_FONT_SMALL);
    char text[13];
    bruce_launcher__format_clock(text, sizeof(text));
    display__set_cursor(3, 2);
    display__print(text);
    (void)bruce_launcher__draw_battery(theme, w - 3, 2, false, 1);
}

/* Height of what bruce_launcher__draw_status_bar() draws, its separator line included. */
static int bruce_launcher__status_h(void) {
    if (bruce_launcher__compact()) return BRUCE_LAUNCHER_COMPACT_HEADER_H + 1;
    return (BRUCE_LAUNCHER_STATUS_H + 1) * bruce_launcher__scale();
}

static uint32_t bruce_launcher__draw_status_bar(const bruce_launcher_theme_t *theme) {
    size_t count = 0;
    uint32_t revision = 0;
    if (status_icon__list(NULL, 0, &count, &revision) != BRUCE_OK) { return revision; }
    if (bruce_launcher__compact()) {
        bruce_launcher__draw_compact_status(theme);
        return revision;
    }
    int w = display__width();
    int s = bruce_launcher__scale();
    display__fill_rect(
        (BRUCE_LAUNCHER_BORDER_PAD + BRUCE_LAUNCHER_STATUS_CORNER_INSET) * s,
        6 * s,
        w - 2 * (BRUCE_LAUNCHER_BORDER_PAD + BRUCE_LAUNCHER_STATUS_CORNER_INSET) * s,
        (BRUCE_LAUNCHER_STATUS_H - 7) * s,
        theme->bg
    );
    display__set_text_color(theme->pri);
    display__set_text_bg_color(theme->bg);
    display__set_text_size(BRUCE_LAUNCHER_FONT_SMALL * s);

    char clock_text[13];
    bruce_launcher__format_clock(clock_text, sizeof(clock_text));
    int clock_x = (BRUCE_LAUNCHER_BORDER_PAD + 8) * s;
    int text_y = BRUCE_LAUNCHER_STATUS_TEXT_Y * s;
    display__set_cursor(clock_x, text_y);
    display__print(clock_text);
    int left_limit = clock_x + (int)strlen(clock_text) * BRUCE_LAUNCHER_FONT_ADVANCE * s + 3 * s;

    int right = w - (BRUCE_LAUNCHER_BORDER_PAD + 8) * s;
    int x = bruce_launcher__draw_battery(theme, right, text_y, true, s);
    if (x != right) x -= 3 * s;

    for (size_t i = count; i > 0; --i) {
        bruce_status_icon_t icon_value;
        if (status_icon__get(i - 1, &icon_value, NULL) != BRUCE_OK) continue;
        const bruce_status_icon_t *icon = &icon_value;
        x -= icon->width * s;
        if (x < left_limit) break;
        display__draw_bitmap_scaled(
            (int16_t)x,
            (int16_t)((7 + (16 - icon->height) / 2) * s),
            icon->bitmap,
            icon->width,
            icon->height,
            (int16_t)(icon->width * s),
            (int16_t)(icon->height * s),
            theme->pri
        );
        x -= 3 * s;
    }
    return revision;
}

/* Draw the main border and horizontal status-line separator. */
static void bruce_launcher__draw_main_border(const bruce_launcher_theme_t *theme) {
    int w = display__width();
    int h = display__height();

    display__fill_screen(theme->bg);
    if (bruce_launcher__compact()) {
        const int16_t line_y = BRUCE_LAUNCHER_COMPACT_HEADER_H;
        display__draw_line(0, line_y, (int16_t)(w - 1), line_y, theme->pri);
        return;
    }
    int s = bruce_launcher__scale();
    int pad = BRUCE_LAUNCHER_BORDER_PAD * s;
    /* Lines s px thick, like the text. */
    for (int i = 0; i < s; ++i) {
        display__draw_round_rect(pad + i, pad + i, w - 2 * (pad + i), h - 2 * (pad + i), 5 * s - i, theme->pri);
    }
    display__fill_rect(pad, BRUCE_LAUNCHER_STATUS_H * s, w - 2 * pad, s, theme->pri);
}

/* The system window, registered with Core's dialog layer (see
 * dialog__set_window_renderer()), so any foreground GUI process gets the
 * same border and status bar with BRUCE_DIALOG_STYLE_WINDOW. */
static void bruce_launcher__window_draw_border(void *context) {
    (void)context;
    bruce_launcher_theme_t theme;
    bruce_launcher__get_theme(&theme);
    bruce_launcher__draw_main_border(&theme);
}

/* The choice array of the launcher submenu dialog currently on screen, or
 * {0} when none is. dialog__choice() re-reads choices[i].label on every frame
 * it draws, so re-resolving the labels here -- from the status redraw it
 * already runs on a timer -- is what keeps a toggle entry ("Connect WiFi" vs
 * "Disconnect WiFi") honest while the user sits in the menu watching the
 * BG=1 command behind it finish. Set only for the duration of the
 * dialog__choice() call that owns it; see bruce_launcher__run_gui_menu(). */
static struct {
    bruce_dialog_choice_t *choices;
    const bruce_launcher_entry_t *entries;
    int count;
} s_live_choices;

static void bruce_launcher__refresh_live_choices(void) {
    for (int i = 0; i < s_live_choices.count; ++i) {
        s_live_choices.choices[i].label = bruce_launcher__entry_label(&s_live_choices.entries[i]);
        s_live_choices.choices[i].value = s_live_choices.choices[i].label;
        s_live_choices.choices[i].icon_name = s_live_choices.entries[i].icon_name;
        s_live_choices.choices[i].right_text = NULL;
    }
}

static void bruce_launcher__window_draw_status(void *context) {
    (void)context;
    bruce_launcher__refresh_live_choices();
    bruce_launcher_theme_t theme;
    bruce_launcher__get_theme(&theme);
    (void)bruce_launcher__draw_status_bar(&theme);
}

static void bruce_launcher__draw_centered_text(
    const char *text, int y, int font_size, const bruce_launcher_theme_t *theme
) {
    int text_w = (int)strlen(text) * BRUCE_LAUNCHER_FONT_ADVANCE * font_size;
    display__set_text_size(font_size);
    display__set_text_color(theme->pri);
    display__set_text_bg_color(theme->bg);
    display__set_cursor((display__width() - text_w) / 2, y);
    display__print(text);
}

/* Truncates `text` into `buffer` (capacity `buffer_size`) to fit `max_width`
 * px at `font_size` (a single trailing "." stands in for an ellipsis --
 * there's rarely room for more on the narrow strips this is used for).
 * Returns the pixel width of the truncated text, or 0 if `text` is empty or
 * the budget is too small for even one character (buffer left untouched). */
static int bruce_launcher__truncate_label(
    const char *text, int font_size, int max_width, char *buffer, size_t buffer_size
) {
    if (text == NULL || text[0] == '\0' || max_width <= 0) return 0;
    int advance = BRUCE_LAUNCHER_FONT_ADVANCE * font_size;
    int max_chars = advance > 0 ? max_width / advance : 0;
    if (max_chars <= 0) return 0;

    size_t len = strlen(text);
    if ((int)len > max_chars) {
        int keep = max_chars > 1 ? max_chars - 1 : max_chars;
        if (keep >= (int)buffer_size) keep = (int)buffer_size - 1;
        memcpy(buffer, text, (size_t)keep);
        buffer[keep] = '\0';
        if (max_chars > 1) strncat(buffer, ".", buffer_size - strlen(buffer) - 1);
    } else {
        if (len >= buffer_size) len = buffer_size - 1;
        memcpy(buffer, text, len);
        buffer[len] = '\0';
    }
    return (int)strlen(buffer) * advance;
}

/* Truncates `text` to fit `max_width` px at `font_size` and draws it
 * centered at (cx, y). No-ops on an empty string or a too-small budget. */
static void bruce_launcher__draw_label_fit(
    const char *text, int cx, int y, int font_size, int max_width, uint16_t color, uint16_t bg
) {
    char buffer[40];
    int text_w = bruce_launcher__truncate_label(text, font_size, max_width, buffer, sizeof(buffer));
    if (text_w <= 0) return;
    display__set_text_size(font_size);
    display__set_text_color(color);
    display__set_text_bg_color(bg);
    display__set_cursor((int16_t)(cx - text_w / 2), (int16_t)y);
    display__print(buffer);
}

/* Truncates `text` to fit `max_width` px at `font_size` and draws it
 * left-aligned starting at x, vertically centered on `cy`. Used by the
 * vertical list layout, where every row's label starts at the same left
 * edge instead of being centered under an icon. */
static void bruce_launcher__draw_label_left(
    const char *text, int x, int cy, int font_size, int max_width, uint16_t color, uint16_t bg
) {
    char buffer[40];
    int text_w = bruce_launcher__truncate_label(text, font_size, max_width, buffer, sizeof(buffer));
    if (text_w <= 0) return;
    display__set_text_size(font_size);
    display__set_text_color(color);
    display__set_text_bg_color(bg);
    display__set_cursor((int16_t)x, (int16_t)(cy - 4 * font_size));
    display__print(buffer);
}

/* Thin vertical scrollbar: a track from (x, y) down `h` px, with a thumb
 * sized to the visible fraction of `total` rows/cells and positioned at
 * `window_start`'s fraction of the scrollable range. No-ops when everything
 * already fits (total <= visible). */
static void bruce_launcher__draw_scrollbar(
    int x, int y, int h, int window_start, int visible, int total, const bruce_launcher_theme_t *theme
) {
    if (total <= visible || h <= 4 || visible <= 0) return;
    int s = bruce_launcher__scale();
    display__fill_rect((int16_t)x, (int16_t)y, 3 * s, (int16_t)h, theme->bg);
    display__draw_rect((int16_t)x, (int16_t)y, 3 * s, (int16_t)h, theme->sec);
    int thumb_h = h * visible / total;
    if (thumb_h < 6 * s) thumb_h = 6 * s;
    if (thumb_h > h) thumb_h = h;
    int max_scroll = total - visible;
    int thumb_y = max_scroll > 0 ? y + (h - thumb_h) * window_start / max_scroll : y;
    display__fill_rect((int16_t)x, (int16_t)thumb_y, 3 * s, (int16_t)thumb_h, theme->pri);
}

/* Scrolls `*window_start` by the minimum amount needed to keep `index`
 * (a row of the list) inside the `visible`-row window, instead of recomputing a
 * "recentered" window from scratch every frame. Recomputing fresh each call
 * -- window_start = index - visible/2 -- collapses to a *constant* offset
 * for every index that isn't near either end of the list (window_start
 * cancels out of index - window_start), so the highlighted row never
 * visibly moves: it sits pinned at row `visible/2` -- which, for an even
 * `visible`, is past the true middle, reading as pinned near the bottom --
 * while the list scrolls underneath it. Keeping window_start in caller
 * state and only nudging it when the selection would leave the window
 * makes the highlight track the selection like a normal scrolling list:
 * moving by one row at a time, only scrolling the window once the
 * selection reaches its top/bottom edge. */
static void bruce_launcher__scroll_follow(int index, int visible, int total, int *window_start) {
    if (visible >= total) {
        *window_start = 0;
        return;
    }
    if (*window_start > index) *window_start = index;
    if (*window_start < index - visible + 1) *window_start = index - visible + 1;
    if (*window_start < 0) *window_start = 0;
    if (*window_start > total - visible) *window_start = total - visible;
}

static void bruce_launcher__carousel_icon_sizes(int *out_large, int *out_small) {
    int s = bruce_launcher__scale();
    bool narrow = display__width() / s < 180;
    *out_large = (narrow ? 52 : 64) * s;
    *out_small = (narrow ? 28 : 36) * s;
}

/* Shared layout math for the horizontal carousel: where the focused icon
 * sits, how far its neighbors are offset along the axis of motion, and
 * where the label line goes. Used by both the static draw (below) and the
 * sliding transition, so a resting frame drawn by either one lines up
 * pixel-for-pixel with the other. (The vertical layout is a plain scrolling
 * list -- see bruce_launcher__draw_root_menu_list -- and needs none of
 * this.) */
static void bruce_launcher__carousel_geometry_h(
    int large, int *out_cx, int *out_cy, int *out_spacing_x, int *out_label_y
) {
    int w = display__width();
    int h = display__height();
    int s = bruce_launcher__scale();
    int content_h = h - BRUCE_LAUNCHER_STATUS_H * s;
    *out_cx = w / 2;
    *out_cy = BRUCE_LAUNCHER_STATUS_H * s + content_h * 2 / 5;
    *out_spacing_x = w / 2 - w / 7;
    *out_label_y = *out_cy + large / 2 + 6 * s;
}

static void bruce_launcher__draw_root_menu_carousel(
    const bruce_launcher_menu_t *menu, int selected, const bruce_launcher_theme_t *theme,
    const bruce_launcher_render_config_t *render
) {
    int large, small;
    bruce_launcher__carousel_icon_sizes(&large, &small);
    int cx, cy, spacing_x, label_y;
    bruce_launcher__carousel_geometry_h(large, &cx, &cy, &spacing_x, &label_y);

    int previous = (selected + menu->entry_count - 1) % menu->entry_count;
    int next = (selected + 1) % menu->entry_count;
    const bruce_launcher_entry_t *entries = bruce_launcher__menu_entries(menu);

    if (menu->entry_count > 1) {
        bruce_launcher__draw_entry_icon(&entries[previous], cx - spacing_x, cy, small, theme->sec);
        bruce_launcher__draw_entry_icon(&entries[next], cx + spacing_x, cy, small, theme->sec);
    }
    bruce_launcher__draw_entry_icon(&entries[selected], cx, cy, large, theme->pri);

    int s = bruce_launcher__scale();
    if (render->carousel_labels != BRUCE_LAUNCHER_LABELS_NONE) {
        bruce_launcher__draw_centered_text(
            bruce_launcher__entry_label(&entries[selected]), label_y, BRUCE_LAUNCHER_FONT_MEDIUM * s, theme
        );
    }
    if (render->carousel_labels == BRUCE_LAUNCHER_LABELS_ALL && menu->entry_count > 1) {
        int w = display__width();
        int screen_budget = w / 7;
        int half_budget = spacing_x < screen_budget ? spacing_x : screen_budget;
        int side_max_width = 2 * half_budget - 8 * s;
        bruce_launcher__draw_label_fit(
            bruce_launcher__entry_label(&entries[previous]), cx - spacing_x, cy + small / 2 + 3 * s,
            BRUCE_LAUNCHER_FONT_SMALL * s, side_max_width, theme->sec, theme->bg
        );
        bruce_launcher__draw_label_fit(
            bruce_launcher__entry_label(&entries[next]), cx + spacing_x, cy + small / 2 + 3 * s,
            BRUCE_LAUNCHER_FONT_SMALL * s, side_max_width, theme->sec, theme->bg
        );
    }
}

/* Vertical layout: a plain scrolling list, one row per entry -- icon on the
 * left, label filling the rest of the row to the right, selected row picked
 * out with a filled card behind both. Every row is the same size; nothing
 * grows, shrinks, or slides, so rows can never overlap each other or their
 * own label the way the old stacked-icon carousel could. When more entries
 * exist than fit on screen, the window scrolls to keep the selection
 * visible and a scrollbar on the right edge shows where in the list that
 * window sits. */
/* The list layout's rows: how many show, their height, and where the first
 * one starts. Shared by the draw and by taps, so a tap hits the row drawn. */
static int bruce_launcher__list_rows(int count, int *out_row_h, int *out_list_top) {
    int h = display__height();
    int s = bruce_launcher__scale();
    int top = (BRUCE_LAUNCHER_STATUS_H + 4) * s;
    int content_h = h - (BRUCE_LAUNCHER_BORDER_PAD + 2) * s - top;
    int icon_size = (display__width() / s < 180 ? 24 : 32) * s;
    int row_h = icon_size + 14 * s;
    if (row_h > content_h) row_h = content_h;
    int visible = row_h > 0 ? content_h / row_h : 1;
    if (visible < 1) visible = 1;
    if (visible > count) visible = count;
    *out_row_h = row_h;
    *out_list_top = top + (content_h - visible * row_h) / 2;
    return visible;
}

static void bruce_launcher__draw_root_menu_list(
    const bruce_launcher_menu_t *menu, int selected, const bruce_launcher_theme_t *theme,
    const bruce_launcher_render_config_t *render, int *scroll_state
) {
    int w = display__width();
    int h = display__height();
    int s = bruce_launcher__scale();
    int pad = BRUCE_LAUNCHER_BORDER_PAD * s;
    int top = (BRUCE_LAUNCHER_STATUS_H + 4) * s;
    int content_h = h - pad - 2 * s - top;
    int count = menu->entry_count;

    int icon_size = (w / s < 180 ? 24 : 32) * s;
    int row_h, list_top;
    int visible = bruce_launcher__list_rows(count, &row_h, &list_top);
    bool scrollable = count > visible;

    bruce_launcher__scroll_follow(selected, visible, count, scroll_state);
    int window_start = *scroll_state;
    int scrollbar_w = scrollable ? 10 * s : 0;

    int icon_x = pad + 8 * s + icon_size / 2;
    int text_x = pad + 8 * s + icon_size + 10 * s;
    int text_max_w = w - pad - 6 * s - scrollbar_w - text_x;

    const bruce_launcher_entry_t *entries = bruce_launcher__menu_entries(menu);
    for (int i = 0; i < visible; ++i) {
        int index = window_start + i;
        if (index >= count) break;
        bool is_selected = index == selected;
        int row_y = list_top + i * row_h;
        int row_cy = row_y + row_h / 2;

        if (is_selected) {
            display__fill_round_rect(
                (int16_t)(pad + 3 * s), (int16_t)(row_y + s), (int16_t)(w - 2 * pad - 6 * s - scrollbar_w),
                (int16_t)(row_h - 2 * s), 4 * s, theme->pri
            );
        }
        uint16_t fg = is_selected ? theme->bg : theme->pri;
        bruce_launcher__draw_entry_icon(&entries[index], icon_x, row_cy, icon_size, fg);
        if (render->carousel_labels != BRUCE_LAUNCHER_LABELS_NONE) {
            bruce_launcher__draw_label_left(
                bruce_launcher__entry_label(&entries[index]), text_x, row_cy, BRUCE_LAUNCHER_FONT_MEDIUM * s,
                text_max_w, fg, is_selected ? theme->pri : theme->bg
            );
        }
    }

    if (scrollable) {
        bruce_launcher__draw_scrollbar(w - pad - 6 * s, top, content_h, window_start, visible, count, theme);
    }
}

/* Compact view: the selected entry's icon sized to the space left, neighbors beside it, label below. */
static void bruce_launcher__draw_root_menu_compact(
    const bruce_launcher_menu_t *menu, int selected, const bruce_launcher_theme_t *theme
) {
    int w = display__width();
    int h = display__height();
    int16_t char_w = BRUCE_LAUNCHER_FONT_ADVANCE, char_h = 10;
    (void)display__get_font_metrics(&char_w, &char_h);
    int top = BRUCE_LAUNCHER_COMPACT_HEADER_H + 3;
    int label_y = h - 2 - char_h;
    int icon_size = label_y - 2 - top;
    if (icon_size > 32) icon_size = 32;
    const bruce_launcher_entry_t *entries = bruce_launcher__menu_entries(menu);
    const bruce_launcher_entry_t *entry = &entries[selected];
    if (icon_size >= 8) {
        int icon_cy = top + (label_y - 2 - top) / 2;
        bruce_launcher__draw_entry_icon(entry, w / 2, icon_cy, icon_size, theme->pri);
        int side_size = icon_size * 2 / 3;
        if (menu->entry_count > 1 && side_size >= 8) {
            int spacing = w / 3;
            int max_spacing = w / 2 - side_size / 2 - 3;
            if (spacing > max_spacing) spacing = max_spacing;
            int previous = (selected + menu->entry_count - 1) % menu->entry_count;
            int next = (selected + 1) % menu->entry_count;
            int left_x = w / 2 - spacing;
            int right_x = w / 2 + spacing;
            bruce_launcher__draw_entry_icon(&entries[previous], left_x, icon_cy, side_size, theme->sec);
            bruce_launcher__draw_entry_icon(&entries[next], right_x, icon_cy, side_size, theme->sec);
        }
    }
    const char *label = bruce_launcher__entry_label(entry);
    bruce_launcher__draw_label_fit(
        label, w / 2, label_y, BRUCE_LAUNCHER_FONT_SMALL, w - 8, theme->pri, theme->bg
    );
}

/* Root-menu entry point for the carousel and list layouts (see
 * bruce_launcher_config.h); the grid is Core's grid dialog (see
 * bruce_launcher__run_root_grid()). Nested submenus never call this --
 * they always use Core's list dialog, regardless of the root's layout. */
static void bruce_launcher__draw_root_menu(
    const bruce_launcher_menu_t *menu, int selected, const bruce_launcher_theme_t *theme,
    const bruce_launcher_render_config_t *render, int *scroll_state
) {
    int w = display__width();
    int h = display__height();
    if (menu->entry_count == 0) {
        int s = bruce_launcher__scale();
        display__set_text_size(BRUCE_LAUNCHER_FONT_SMALL * s);
        display__set_text_color(theme->text_muted);
        display__set_text_bg_color(theme->bg);
        const char *empty_label = "No entries";
        int text_w = (int)strlen(empty_label) * BRUCE_LAUNCHER_FONT_ADVANCE * BRUCE_LAUNCHER_FONT_SMALL * s;
        display__set_cursor((w - text_w) / 2, (h + BRUCE_LAUNCHER_STATUS_H * s) / 2);
        display__print(empty_label);
        return;
    }
    if (bruce_launcher__compact()) {
        bruce_launcher__draw_root_menu_compact(menu, selected, theme);
        return;
    }

    switch (render->layout) {
        case BRUCE_LAUNCHER_LAYOUT_CAROUSEL_V:
            bruce_launcher__draw_root_menu_list(menu, selected, theme, render, scroll_state);
            return;
        default: bruce_launcher__draw_root_menu_carousel(menu, selected, theme, render); return;
    }
}

/* What a tap (a touch, or a mouse click) at x, y does to the root menu, as
 * the key it stands for: in the carousels a side icon steps to it and the
 * middle one opens; in the list a row opens, after selecting it. 0 for
 * nothing there. */
static int32_t bruce_launcher__tap_code(
    const bruce_launcher_menu_t *menu, const bruce_launcher_render_config_t *render, int *selected,
    int scroll_state, int x, int y
) {
    if (menu->entry_count == 0) return 0;
    int w = display__width();
    if (bruce_launcher__compact()) {
        return x < w / 3 ? BRUCE_INPUT_CODE_LEFT : x >= w - w / 3 ? BRUCE_INPUT_CODE_RIGHT : BRUCE_INPUT_CODE_SELECT;
    }
    if (y < BRUCE_LAUNCHER_STATUS_H * bruce_launcher__scale()) return 0;
    if (render->layout == BRUCE_LAUNCHER_LAYOUT_CAROUSEL_V) {
        int row_h, list_top;
        int visible = bruce_launcher__list_rows(menu->entry_count, &row_h, &list_top);
        if (row_h <= 0 || y < list_top || y >= list_top + visible * row_h) return 0;
        int index = scroll_state + (y - list_top) / row_h;
        if (index >= menu->entry_count) return 0;
        *selected = index;
        return BRUCE_INPUT_CODE_SELECT;
    }
    int large, small;
    bruce_launcher__carousel_icon_sizes(&large, &small);
    int cx, cy, spacing_x, label_y;
    bruce_launcher__carousel_geometry_h(large, &cx, &cy, &spacing_x, &label_y);
    if (x < cx - large / 2) return menu->entry_count > 1 ? BRUCE_INPUT_CODE_LEFT : 0;
    if (x >= cx + large / 2) return menu->entry_count > 1 ? BRUCE_INPUT_CODE_RIGHT : 0;
    return BRUCE_INPUT_CODE_SELECT;
}

static uint16_t bruce_launcher__blend_color(uint16_t from, uint16_t to, int amount) {
    int inverse = BRUCE_LAUNCHER_EASING_SCALE - amount;
    int r = (((from >> 11) & 0x1f) * inverse + ((to >> 11) & 0x1f) * amount) / BRUCE_LAUNCHER_EASING_SCALE;
    int g = (((from >> 5) & 0x3f) * inverse + ((to >> 5) & 0x3f) * amount) / BRUCE_LAUNCHER_EASING_SCALE;
    int b = ((from & 0x1f) * inverse + (to & 0x1f) * amount) / BRUCE_LAUNCHER_EASING_SCALE;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static int bruce_launcher__wrap_index(int index, int count) {
    index %= count;
    return index < 0 ? index + count : index;
}

/* center_x/center_y is where the focused (relative==0) icon sits;
 * spacing_x is how far one full step moves along the horizontal axis of
 * motion. When `label_width` is > 0 (LABELS_ALL), an icon that is at least
 * halfway to a side slot -- the same halfway point that decides z-order and
 * which entry owns the big centered label below -- also gets its own small
 * label drawn at its live position. That single threshold is what keeps the
 * side labels sliding continuously in step with their icons instead of
 * popping in only once the slide finishes: whichever icon is fading out of
 * "focused" past the midpoint is already fading its label in as a side
 * label, and vice versa for the icon fading into focus. */
static void bruce_launcher__draw_sliding_icon(
    const bruce_launcher_menu_t *menu, int from, int relative, int direction, int progress, int center_x,
    int center_y, int spacing_x, int small, int large, int label_width, const bruce_launcher_theme_t *theme
) {
    int position = relative * BRUCE_LAUNCHER_EASING_SCALE - direction * progress;
    int distance = abs(position);
    if (distance > BRUCE_LAUNCHER_EASING_SCALE) { distance = BRUCE_LAUNCHER_EASING_SCALE; }
    int size = large - (large - small) * distance / BRUCE_LAUNCHER_EASING_SCALE;
    uint16_t color = bruce_launcher__blend_color(theme->pri, theme->sec, distance);
    int x = center_x + position * spacing_x / BRUCE_LAUNCHER_EASING_SCALE;
    int entry = bruce_launcher__wrap_index(from + relative, menu->entry_count);
    const bruce_launcher_entry_t *drawn = &bruce_launcher__menu_entries(menu)[entry];
    bruce_launcher__draw_entry_icon(drawn, x, center_y, size, color);

    if (label_width > 0 && 2 * distance >= BRUCE_LAUNCHER_EASING_SCALE) {
        bruce_launcher__draw_label_fit(
            bruce_launcher__entry_label(drawn), x, center_y + size / 2 + 3 * bruce_launcher__scale(),
            BRUCE_LAUNCHER_FONT_SMALL * bruce_launcher__scale(), label_width, color, theme->bg
        );
    }
}

static void bruce_launcher__draw_root_transition(
    const bruce_launcher_menu_t *menu, int from, int direction, int progress,
    const bruce_launcher_theme_t *theme, const bruce_launcher_render_config_t *render
) {
    int large, small;
    bruce_launcher__carousel_icon_sizes(&large, &small);
    int cx, cy, spacing_x, label_y;
    bruce_launcher__carousel_geometry_h(large, &cx, &cy, &spacing_x, &label_y);
    int outer_before = direction > 0 ? -1 : 1;
    int outer_after = direction > 0 ? 2 : -2;
    int destination = direction;

    int label_width = 0;
    if (render->carousel_labels == BRUCE_LAUNCHER_LABELS_ALL && menu->entry_count > 1) {
        int w = display__width();
        int screen_budget = w / 7;
        int half_budget = spacing_x < screen_budget ? spacing_x : screen_budget;
        label_width = 2 * half_budget - 8 * bruce_launcher__scale();
    }

    bruce_launcher__draw_sliding_icon(
        menu, from, outer_before, direction, progress, cx, cy, spacing_x, small, large, label_width, theme
    );
    bruce_launcher__draw_sliding_icon(
        menu, from, outer_after, direction, progress, cx, cy, spacing_x, small, large, label_width, theme
    );
    if (progress < BRUCE_LAUNCHER_EASING_SCALE / 2) {
        bruce_launcher__draw_sliding_icon(
            menu, from, destination, direction, progress, cx, cy, spacing_x, small, large, label_width, theme
        );
        bruce_launcher__draw_sliding_icon(
            menu, from, 0, direction, progress, cx, cy, spacing_x, small, large, label_width, theme
        );
    } else {
        bruce_launcher__draw_sliding_icon(
            menu, from, 0, direction, progress, cx, cy, spacing_x, small, large, label_width, theme
        );
        bruce_launcher__draw_sliding_icon(
            menu, from, destination, direction, progress, cx, cy, spacing_x, small, large, label_width, theme
        );
    }

    if (render->carousel_labels != BRUCE_LAUNCHER_LABELS_NONE) {
        int label_entry = progress < BRUCE_LAUNCHER_EASING_SCALE / 2
                              ? from
                              : bruce_launcher__wrap_index(from + direction, menu->entry_count);
        bruce_launcher__draw_centered_text(
            bruce_launcher__entry_label(&bruce_launcher__menu_entries(menu)[label_entry]), label_y,
            BRUCE_LAUNCHER_FONT_MEDIUM * bruce_launcher__scale(), theme
        );
    }
}

static int bruce_launcher__navigation_direction(int32_t code) {
    switch (code) {
        case BRUCE_INPUT_CODE_LEFT:
        case BRUCE_INPUT_CODE_UP:
        case BRUCE_INPUT_CODE_PREV: return -1;
        case BRUCE_INPUT_CODE_RIGHT:
        case BRUCE_INPUT_CODE_DOWN:
        case BRUCE_INPUT_CODE_NEXT: return 1;
        default: return 0;
    }
}

/* Slides the horizontal carousel from `from` one step in `direction` (-1 or
 * +1). Repeated navigation presses replace the in-flight transition with one
 * from the newest selection, so rapid input cannot queue a full animation per
 * press. The last frame (linear == EASING_SCALE) is drawn with the plain
 * static renderer instead of the transition one, at the settled index, so
 * it comes out pixel-identical to what a plain redraw of that selection
 * would show. (Only the horizontal carousel animates; the vertical list
 * has no icons to slide.) */
static bruce_result_t bruce_launcher__animate_root_menu(
    const bruce_launcher_menu_t *menu, int from, int direction, int *selected, const bruce_launcher_theme_t *theme,
    const bruce_launcher_render_config_t *render, uint32_t *icon_revision
) {
    uint64_t started_at = runtime__now();
    for (;;) {
        uint64_t elapsed = runtime__now() - started_at;
        int linear = elapsed >= BRUCE_LAUNCHER_SLIDE_DURATION_MS
                         ? BRUCE_LAUNCHER_EASING_SCALE
                         : (int)(elapsed * BRUCE_LAUNCHER_EASING_SCALE / BRUCE_LAUNCHER_SLIDE_DURATION_MS);
        int progress = linear * linear * (3 * BRUCE_LAUNCHER_EASING_SCALE - 2 * linear) /
                       (BRUCE_LAUNCHER_EASING_SCALE * BRUCE_LAUNCHER_EASING_SCALE);

        bruce_result_t frame;
        do {
            frame = display__begin_frame();
            if (frame == BRUCE_ERR_NOT_FOREGROUND) { runtime__sleep(BRUCE_LAUNCHER_BACKGROUND_WAIT_MS); }
        } while (frame == BRUCE_ERR_NOT_FOREGROUND);
        if (frame != BRUCE_OK) { return frame; }

        bruce_launcher__draw_main_border(theme);
        if (linear == BRUCE_LAUNCHER_EASING_SCALE) {
            int settled = bruce_launcher__wrap_index(from + direction, menu->entry_count);
            bruce_launcher__draw_root_menu_carousel(menu, settled, theme, render);
        } else {
            bruce_launcher__draw_root_transition(menu, from, direction, progress, theme, render);
        }
        *icon_revision = bruce_launcher__draw_status_bar(theme);
        frame = display__present();
        if (frame != BRUCE_OK) { return frame; }
        if (linear == BRUCE_LAUNCHER_EASING_SCALE) { return BRUCE_OK; }

        bruce_input_event_t event;
        while (input__peek(&event) == BRUCE_OK) {
            if (event.action != BRUCE_INPUT_PRESS) {
                (void)input__read(&event, 0);
                continue;
            }
            int next_direction = bruce_launcher__navigation_direction(event.code);
            if (next_direction == 0) { break; }
            (void)input__read(&event, 0);
            from = *selected;
            direction = next_direction;
            *selected = bruce_launcher__wrap_index(*selected + direction, menu->entry_count);
            started_at = runtime__now();
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Command dispatch                                                           */
/* -------------------------------------------------------------------------- */

/* True iff the command's leading "key=value" environment tokens (the same ones
 * app_runner__run_command() parses off the front of the line) assign `name`. */
static bool bruce_launcher__command_sets(const char *command, const char *name) {
    size_t name_len = strlen(name);
    const char *cursor = command;
    for (;;) {
        while (*cursor == ' ') cursor++;
        const char *token_end = cursor;
        while (*token_end != '\0' && *token_end != ' ') token_end++;
        size_t token_len = (size_t)(token_end - cursor);
        if (token_len == 0 || memchr(cursor, '=', token_len) == NULL) return false;
        if (token_len > name_len && cursor[name_len] == '=' && strncmp(cursor, name, name_len) == 0) {
            return true;
        }
        cursor = token_end;
    }
}

static int bruce_launcher__run_entry(const bruce_launcher_entry_t *entry) {
    /* Everything launched from the GUI menu is GUI=1 unless the entry opts out
     * explicitly, including "BG=1" entries: those run headless (they never take
     * the foreground, so the launcher stays on screen), but GUI=1 is what makes
     * their notification__push()es render as banners instead of going to a
     * console nobody is looking at. process__foreground_push_locked() -- not
     * gui_requested -- is what makes a process a switch target, so a background
     * worker with no screen still never appears in the process switcher.
     *
     * BG itself is left to app_runner__run_command() to parse off the line; the
     * launcher only picks the default for entries that don't say. */
    const char *command = entry->command;
    char *prefixed_command = NULL;
    if (runtime__is_gui_requested() && !bruce_launcher__command_sets(entry->command, "GUI")) {
        size_t capacity = strlen(entry->command) + sizeof("GUI=1 ");
        prefixed_command = (char *)memory__malloc(capacity);
        if (prefixed_command == NULL) return BRUCE_ERR_NO_MEMORY;
        snprintf(prefixed_command, capacity, "GUI=1 %s", entry->command);
        command = prefixed_command;
    }
    int result = app_runner__run_command(command, BRUCE_LAUNCH_FOREGROUND);
    memory__free(prefixed_command);

    if (result < 0) {
        const size_t message_capacity = 128;
        char *message = (char *)memory__malloc(message_capacity);
        if (message != NULL) {
            ext_mem_loader__format_error_message(
                bruce_launcher__entry_label(entry), result, message, message_capacity
            );
            (void)dialog__message(BRUCE_DIALOG_ERROR, "Launch failed", message);
            memory__free(message);
        }
    }
    return result;
}

/* -------------------------------------------------------------------------- */
/* Command palette                                                           */
/* -------------------------------------------------------------------------- */

typedef struct {
    const bruce_launcher_entry_t *entry;
    char label[BRUCE_LAUNCHER_PALETTE_LABEL_MAX];
    char icon_name[BRUCE_LAUNCHER_ICON_NAME_MAX];
} bruce_launcher_palette_item_t;

/* Recursively collects every leaf command reachable from `menu` into `out`,
 * depth-first, stopping once `capacity` is reached. A submenu is never added
 * as a row of its own -- selecting one would just open it, which a search is
 * better served skipping straight past to its actual commands -- it's only
 * recursed into; BACK entries are skipped outright as navigation
 * placeholders, not commands.
 *
 * Each collected row's `label` is its full breadcrumb (e.g. "WiFi > Wifi
 * Atks > Target Atks"), built up through `breadcrumb` as the recursion
 * descends, and its `icon_name` is its own if it has one, otherwise
 * `inherited_icon` -- the nearest ancestor submenu's icon -- so every command
 * under "WiFi" reads with the WiFi icon even though only the submenu entry
 * itself carries "wifi" in the launcher's config tree. Returns the new
 * count. */
static int bruce_launcher__flatten_menu(
    const bruce_launcher_menu_t *menu, const char *breadcrumb, const char *inherited_icon,
    bruce_launcher_palette_item_t *out, int capacity, int count
) {
    const bruce_launcher_entry_t *entries = bruce_launcher__menu_entries(menu);
    for (int i = 0; i < menu->entry_count && count < capacity; ++i) {
        const bruce_launcher_entry_t *entry = &entries[i];
        if (entry->kind == BRUCE_LAUNCHER_ENTRY_BACK) continue;

        char path[BRUCE_LAUNCHER_PALETTE_LABEL_MAX];
        const char *label = bruce_launcher__entry_label(entry);
        if (breadcrumb[0] == '\0') {
            snprintf(path, sizeof(path), "%s", label);
        } else {
            snprintf(path, sizeof(path), "%s > %s", breadcrumb, label);
        }
        const char *icon = entry->icon_name[0] != '\0' ? entry->icon_name : inherited_icon;

        if (entry->kind == BRUCE_LAUNCHER_ENTRY_SUBMENU) {
            const bruce_launcher_menu_t *submenu = bruce_launcher__entry_submenu(menu, entry);
            if (submenu != NULL) count = bruce_launcher__flatten_menu(submenu, path, icon, out, capacity, count);
            continue;
        }

        out[count].entry = entry;
        snprintf(out[count].label, sizeof(out[count].label), "%s", path);
        snprintf(out[count].icon_name, sizeof(out[count].icon_name), "%s", icon != NULL ? icon : "");
        count++;
    }
    return count;
}

/* Opens a live-filtering search over every command the launcher knows about,
 * seeded with `first_char` (the printable keypress that triggered it -- see
 * the root menu's input loop below). The search box, list, scrolling and
 * marquee-scrolling row text are all Core's dialog__choice_ex() search
 * (bruce_dialog_options_t.query) -- the same searchable choice list any
 * other app can use -- so the palette is just this screen's data:
 * flatten the tree, hand it over, act on whatever came back. Runs until the
 * user picks a command (launched exactly as SELECT on the root menu would)
 * or backs out; either way the caller's next frame repaints the root menu,
 * so this doesn't need to leave the screen in any particular state. */
static void bruce_launcher__run_command_palette(const bruce_launcher_menu_t *root, char first_char) {
    bruce_launcher_palette_item_t *items =
        (bruce_launcher_palette_item_t *)memory__calloc(BRUCE_LAUNCHER_PALETTE_MAX_ITEMS, sizeof(*items));
    bruce_dialog_choice_t *choices =
        (bruce_dialog_choice_t *)memory__calloc(BRUCE_LAUNCHER_PALETTE_MAX_ITEMS, sizeof(*choices));
    if (items == NULL || choices == NULL) {
        memory__free(items);
        memory__free(choices);
        return;
    }
    int item_count = bruce_launcher__flatten_menu(root, "", NULL, items, BRUCE_LAUNCHER_PALETTE_MAX_ITEMS, 0);
    if (item_count == 0) {
        memory__free(items);
        memory__free(choices);
        return;
    }
    for (int i = 0; i < item_count; ++i) {
        choices[i].label = items[i].label;
        choices[i].value = items[i].label;
        choices[i].icon_name = items[i].icon_name;
        choices[i].right_text = NULL;
    }

    char query[BRUCE_LAUNCHER_PALETTE_QUERY_MAX + 1] = {0};
    if (first_char >= 0x20 && first_char <= 0x7e) {
        query[0] = first_char;
        query[1] = '\0';
    }

    size_t selected = 0;
    bruce_result_t result;
    const bruce_dialog_options_t options = {
        .style = BRUCE_DIALOG_STYLE_WINDOW, .query = query, .query_size = sizeof(query), .query_prompt = "Find: "
    };
    for (;;) {
        result = dialog__choice_ex(NULL, NULL, choices, (size_t)item_count, &selected, &options);
        if (result == BRUCE_ERR_CANCELLED && display__await_redraw()) {
            /* Foreground was lost (alt-tab, system_menu, ...) and has now
             * returned: reopen the search with whatever the user had already
             * typed, instead of treating the handoff as the user backing all
             * the way out to the root menu. */
            (void)input__flush();
            continue;
        }
        break;
    }
    memory__free(choices);
    if (result == BRUCE_OK && selected < (size_t)item_count) {
        (void)bruce_launcher__run_entry(items[selected].entry);
        (void)input__flush();
    }
    memory__free(items);
}

/* -------------------------------------------------------------------------- */
/* GUI menu runner                                                            */
/* -------------------------------------------------------------------------- */

/* The root is a horizontal carousel. Nested menus use Core's choice renderer
 * inside the launcher's status bar and outer border. */
typedef enum {
    BRUCE_LAUNCHER_LAUNCH_NONE,
    BRUCE_LAUNCHER_LAUNCH_HOME,   /* A plain start, e.g. the launcher hotkey: show the main menu. */
    BRUCE_LAUNCHER_LAUNCH_CONFIG, /* The settings were asked for: unwind, see s_pending_config. */
} bruce_launcher_launch_t;

typedef struct {
    char buffer[128];
    char *argv[8];
    int argc;
} bruce_launcher_launch_args_t;

/* A "bruce_launcher config ..." start handed to this running instance. The
 * settings don't run where it is noticed, deep in the menus: they write to
 * flash, which needs more stack than is left there. The menus unwind back to
 * bruce_launcher_app_main() instead, which runs them and reopens the menu. */
static bruce_launcher_launch_args_t *s_pending_config;

/* bruce_launcher is single-instance: starting it again while the menu runs
 * brings this process back with the new start's arguments instead. */
static bruce_launcher_launch_t bruce_launcher__take_launch_args(void) {
    bruce_launcher_launch_args_t *args = (bruce_launcher_launch_args_t *)memory__malloc(sizeof(*args));
    if (args == NULL) return BRUCE_LAUNCHER_LAUNCH_NONE;
    args->argc = runtime__take_launch_args(args->buffer, sizeof(args->buffer), args->argv, 8);
    if (args->argc == 0) {
        memory__free(args);
        return BRUCE_LAUNCHER_LAUNCH_NONE;
    }
    if (args->argc >= 2 && strcmp(args->argv[1], "config") == 0) {
        memory__free(s_pending_config);
        s_pending_config = args;
        return BRUCE_LAUNCHER_LAUNCH_CONFIG;
    }
    memory__free(args);
    return BRUCE_LAUNCHER_LAUNCH_HOME;
}

/* Runs the settings s_pending_config asked for; false if none were. */
static bool bruce_launcher__run_pending_config(void) {
    bruce_launcher_launch_args_t *args = s_pending_config;
    if (args == NULL) return false;
    s_pending_config = NULL;
    (void)bruce_launcher_config__run(args->argc - 1, args->argv + 1);
    (void)input__flush();
    memory__free(args);
    return true;
}

/* After a cancelled dialog: true to show it again, false if Back cancelled it.
 * In a preview tile without input it returns every second, so the header
 * clock keeps ticking, or as soon as there is input. */
static bool bruce_launcher__await_redraw(void) {
    const uint32_t step_ms = 20;
    bruce_input_event_t event;
    for (uint32_t waited = 0; waited < BRUCE_LAUNCHER_STATUS_REFRESH_MS; waited += step_ms) {
        if (!process__is_background() || display__width() <= 0 ||
            input__peek(&event) != BRUCE_ERR_NOT_FOREGROUND) {
            return display__await_redraw();
        }
        if (runtime__delay(step_ms) != BRUCE_OK) return false;
    }
    return true;
}

/* The root menu in the grid layout: Core's grid dialog inside the system
 * window, so it draws, scrolls and takes taps exactly like every other
 * grid. Returns false to leave the launcher (Back), true when the layout
 * changed away from the grid. `*selected` carries the highlighted entry
 * across, and back from, the other layouts. */
static int bruce_launcher__run_gui_menu(const bruce_launcher_menu_t *menu);

/* Indices restore the current menu after releasing its read-only tree
 * and loading the saved version. The entry being edited is the last one. */
static struct {
    uint8_t rows[BRUCE_LAUNCHER_TREE_MAX_DEPTH + 1];
    size_t depth;
    bool reload;
} s_edit;

static void bruce_launcher__edit_entry(
    const bruce_launcher_menu_t *menu, const bruce_launcher_menu_t *const *parents, size_t depth, size_t selected
) {
    if (depth > BRUCE_LAUNCHER_TREE_MAX_DEPTH || menu->generated || selected >= (size_t)menu->entry_count) return;
    const bruce_launcher_entry_t *entry = &bruce_launcher__menu_entries(menu)[selected];
    if (entry->kind == BRUCE_LAUNCHER_ENTRY_BACK) return;

    const char **path = depth > 0 ? memory__calloc(depth, sizeof(*path)) : NULL;
    bruce_result_t result = BRUCE_ERR_NO_MEMORY;
    if (depth == 0 || path != NULL) {
        for (size_t i = 0; i + 1 < depth; ++i) path[i] = parents[i]->title;
        if (depth > 0) path[depth - 1] = menu->title;
        result = bruce_launcher_menu_editor__quick(path, depth, entry->label, &selected);
    }
    memory__free(path);
    if (result == BRUCE_OK) {
        s_edit.rows[depth] = (uint8_t)selected;
        s_edit.depth = depth;
        s_edit.reload = true;
    } else if (result != BRUCE_ERR_CANCELLED) {
        (void)dialog__message(BRUCE_DIALOG_ERROR, "Edit launcher entry", result__to_string(result));
    }
}

static bool bruce_launcher__run_root_grid(
    const bruce_launcher_menu_t *menu, bruce_launcher_render_config_t *render, int *selected
) {
    bruce_dialog_choice_t *choices =
        (bruce_dialog_choice_t *)memory__calloc((size_t)menu->entry_count, sizeof(*choices));
    if (choices == NULL) return false;
    const bruce_launcher_entry_t *entries = bruce_launcher__menu_entries(menu);
    size_t picked = *selected < menu->entry_count ? (size_t)*selected : 0;
    bool keep_input = false;
    bool keep_running = true;
    for (;;) {
        if (render->layout != BRUCE_LAUNCHER_LAYOUT_GRID) break;
        if (display__width() <= 0 || display__height() <= 0) {
            (void)runtime__delay(20);
            continue;
        }
        /* Published only across the dialog call, as for the submenus. */
        s_live_choices.choices = choices;
        s_live_choices.entries = entries;
        s_live_choices.count = menu->entry_count;
        bruce_launcher__refresh_live_choices();
        int32_t key = 0;
        bool held = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .layout = BRUCE_DIALOG_LAYOUT_GRID,
            .long_press = true,
            .out_long_press = &held,
            .grid_columns = render->grid_columns,
            .grid_hide_labels = !render->grid_labels,
            .out_key = &key,
            .keep_input = keep_input,
        };
        bruce_result_t result =
            dialog__choice_ex(NULL, NULL, choices, (size_t)menu->entry_count, &picked, &options);
        keep_input = false;
        s_live_choices.count = 0;
        *selected = (int)picked;

        /* A start that brings this back also cancels the dialog. */
        if (bruce_launcher__take_launch_args() != BRUCE_LAUNCHER_LAUNCH_NONE) {
            if (s_pending_config != NULL) break;
            bruce_launcher_config__load(render);
            continue;
        }
        if (result == BRUCE_ERR_CANCELLED) {
            if (bruce_launcher__await_redraw()) {
                keep_input = true; /* See the submenus' same branch. */
                continue;
            }
            keep_running = false;
            break;
        }
        if (result == BRUCE_ERR_NOT_FOREGROUND) {
            (void)runtime__sleep(BRUCE_LAUNCHER_BACKGROUND_WAIT_MS);
            continue;
        }
        if (result != BRUCE_OK) continue;
        if (key != 0) {
            /* Typing starts the command palette, as from the other layouts. */
            bruce_launcher__run_command_palette(menu, (char)key);
            continue;
        }

        if (held) {
            bruce_launcher__edit_entry(menu, NULL, 0, picked);
            if (s_edit.reload) {
                keep_running = false;
                break;
            }
            continue;
        }
        const bruce_launcher_entry_t *entry = &entries[picked];
        if (entry->kind == BRUCE_LAUNCHER_ENTRY_BACK) {
            keep_running = false;
            break;
        }
        if (entry->kind == BRUCE_LAUNCHER_ENTRY_SUBMENU) {
            s_edit.rows[0] = (uint8_t)picked;
            (void)bruce_launcher__run_gui_menu(bruce_launcher__entry_submenu(menu, entry));
            /* It may have stopped for the settings. */
            if (s_pending_config != NULL || s_edit.reload) {
                keep_running = false;
                break;
            }
        } else {
            (void)bruce_launcher__run_entry(entry);
        }
        (void)input__flush();
    }
    memory__free(choices);
    return keep_running;
}

static int bruce_launcher__run_gui_menu(const bruce_launcher_menu_t *menu) {
    bruce_launcher_theme_t theme;
    bruce_launcher__get_theme(&theme);

    if (!menu->is_root) {
        /* Keep submenu navigation on one stack frame. The previous implementation
         * called this function again for every nested submenu, so a deep menu
         * tree exhausted the launcher task stack even though choices were heap
         * allocated. */
        const bruce_launcher_menu_t **parents =
            (const bruce_launcher_menu_t **)memory__calloc(BRUCE_LAUNCHER_MAX_ENTRIES, sizeof(*parents));
        bruce_dialog_choice_t *choices =
            (bruce_dialog_choice_t *)memory__calloc(BRUCE_LAUNCHER_MAX_ENTRIES, sizeof(*choices));
        if (parents == NULL || choices == NULL) {
            memory__free(parents);
            memory__free(choices);
            return BRUCE_ERR_NO_MEMORY;
        }

        (void)input__flush();
        size_t depth = 0;
        const bruce_launcher_menu_t *current = menu;
        /* Persists across a spurious-cancel redraw of the same `current` (see
         * the BRUCE_ERR_CANCELLED/display__await_redraw() branch below) instead
         * of snapping back to row 0 every time; reset to 0 wherever `current`
         * itself actually changes. */
        size_t selected = 0;
        while (depth + 1 < s_edit.depth) {
            size_t row = s_edit.rows[depth + 1];
            if (row >= (size_t)current->entry_count) break;
            const bruce_launcher_entry_t *entry = &bruce_launcher__menu_entries(current)[row];
            const bruce_launcher_menu_t *child = bruce_launcher__entry_submenu(current, entry);
            if (child == NULL) break;
            parents[depth++] = current;
            current = child;
        }
        if (s_edit.depth > 0) selected = s_edit.rows[depth + 1];
        s_edit.depth = 0;

        bool held = false;
        bruce_dialog_options_t submenu_params = {
            .style = BRUCE_DIALOG_STYLE_WINDOW, .long_press = !menu->generated, .out_long_press = &held,
        };
        for (;;) {
            if (bruce_launcher__take_launch_args() != BRUCE_LAUNCHER_LAUNCH_NONE) break;
            const bruce_launcher_entry_t *entries = bruce_launcher__menu_entries(current);
            submenu_params.long_press = !current->generated && depth < BRUCE_LAUNCHER_TREE_MAX_DEPTH;
            if (display__width() <= 0 || display__height() <= 0) {
                (void)runtime__delay(20);
                continue;
            }

            /* Published only across the dialog call: bruce_launcher__window_draw_status()
             * runs on other processes' dialogs too, and must not touch this
             * array once it goes out of scope. The dialog's first frame draws
             * the border, status bar, and list together; presenting a
             * border-only frame here makes submenu transitions flash. */
            s_live_choices.choices = choices;
            s_live_choices.entries = entries;
            s_live_choices.count = current->entry_count;
            bruce_launcher__refresh_live_choices();
            bruce_result_t result = dialog__choice_ex(
                current->title, NULL, choices, (size_t)current->entry_count, &selected, &submenu_params
            );
            submenu_params.keep_input = false; /* one-shot: only meant for the call just made */
            s_live_choices.count = 0;
            /* A start that brings this back also cancels the dialog. */
            if (bruce_launcher__take_launch_args() != BRUCE_LAUNCHER_LAUNCH_NONE) break;
            if (result == BRUCE_ERR_CANCELLED) {
                if (bruce_launcher__await_redraw()) {
                    /* Foreground was lost (alt-tab, system_menu, ...) and has
                     * now returned: redraw the same menu with the same row
                     * still highlighted (dialog__choice_ex() reports
                     * it back in `selected` even on this cancel) instead of
                     * stepping up a level, and skip the next call's usual
                     * flush so a follow-up key already queued (e.g. the
                     * system menu's injected Back press for its "Esc"
                     * button) survives into that redraw instead of being
                     * silently discarded. */
                    submenu_params.keep_input = true;
                    continue;
                }
                /* Esc/Back steps up one level, same as selecting the "Back"
                 * entry below -- not all the way out of the whole submenu
                 * stack. Only at the top of this stack (depth 0) does it
                 * leave the submenu entirely. */
                if (depth == 0) break;
                current = parents[--depth];
                selected = 0;
                (void)input__flush();
                continue;
            }
            if (result == BRUCE_ERR_NOT_FOREGROUND) {
                (void)runtime__sleep(BRUCE_LAUNCHER_BACKGROUND_WAIT_MS);
                continue;
            }
            if (result != BRUCE_OK) continue;

            if (held) {
                bruce_launcher__edit_entry(current, parents, depth + 1, selected);
                if (s_edit.reload) break;
                continue;
            }

            const bruce_launcher_entry_t *entry = &entries[selected];
            if (entry->kind == BRUCE_LAUNCHER_ENTRY_BACK) {
                if (depth == 0) break;
                current = parents[--depth];
                selected = 0;
                (void)input__flush();
                continue;
            }
            if (entry->kind == BRUCE_LAUNCHER_ENTRY_SUBMENU) {
                if (depth >= BRUCE_LAUNCHER_MAX_ENTRIES) continue;
                if (depth + 1 < BRUCE_LAUNCHER_TREE_MAX_DEPTH)
                    s_edit.rows[depth + 1] = (uint8_t)selected;
                parents[depth++] = current;
                current = bruce_launcher__entry_submenu(current, entry);
                selected = 0;
            } else {
                (void)bruce_launcher__run_entry(entry);
            }
            (void)input__flush();
        }
        memory__free(parents);
        memory__free(choices);
        return 0;
    }

    (void)input__flush();

    bruce_launcher_render_config_t render;
    bruce_launcher_config__load(&render);

    int selected = s_edit.rows[0] < menu->entry_count ? s_edit.rows[0] : 0;
    if (s_edit.depth > 0) {
        const bruce_launcher_entry_t *entry = &bruce_launcher__menu_entries(menu)[selected];
        const bruce_launcher_menu_t *child =
            selected < menu->entry_count ? bruce_launcher__entry_submenu(menu, entry) : NULL;
        if (child != NULL) (void)bruce_launcher__run_gui_menu(child);
        else s_edit.depth = 0;
        if (s_edit.reload || s_pending_config != NULL) return 0;
    }
    int last_drawn = -1;
    int last_width = -1;
    int last_height = -1;
    /* Scroll-window state for the list layout, kept across frames so
     * bruce_launcher__scroll_follow() can nudge it rather than recompute it
     * from scratch every draw -- see that function's comment. */
    int scroll_state = 0;
    /* Where the current touch went down; a release near it is a tap. */
    bruce_input_touch_t touch = {0};
    uint32_t icon_revision = UINT32_MAX;
    uint64_t status_drawn_at = 0;
    for (;;) {
        bool restarted = bruce_launcher__take_launch_args() != BRUCE_LAUNCHER_LAUNCH_NONE;
        if (s_pending_config != NULL) return 0; /* Also when a submenu stopped for it. */
        if (restarted) last_drawn = -1;
        if (render.layout == BRUCE_LAUNCHER_LAYOUT_GRID && menu->entry_count > 0) {
            if (!bruce_launcher__run_root_grid(menu, &render, &selected)) return 0;
            last_drawn = -1;
            continue;
        }
        int width = display__width();
        int height = display__height();
        if (width <= 0 || height <= 0) {
            last_drawn = -1;
            last_width = width;
            last_height = height;
            (void)runtime__delay(20);
            continue;
        }
        if (width != last_width || height != last_height) {
            last_drawn = -1;
            last_width = width;
            last_height = height;
        }

        if (selected != last_drawn) {
            bruce_result_t frame = display__begin_frame();
            if (frame == BRUCE_ERR_NOT_FOREGROUND) {
                (void)runtime__sleep(BRUCE_LAUNCHER_BACKGROUND_WAIT_MS);
                continue;
            }
            if (frame != BRUCE_OK) { return frame; }
            bruce_launcher__draw_main_border(&theme);
            bruce_launcher__draw_root_menu(menu, selected, &theme, &render, &scroll_state);
            icon_revision = bruce_launcher__draw_status_bar(&theme);
            status_drawn_at = runtime__now();
            frame = display__present();
            if (frame != BRUCE_OK) { return frame; }
            last_drawn = selected;
        }

        size_t icon_count = 0;
        uint32_t current_revision = 0;
        uint64_t now = runtime__now();
        if ((status_icon__list(NULL, 0, &icon_count, &current_revision) == BRUCE_OK &&
             current_revision != icon_revision) ||
            now - status_drawn_at >= BRUCE_LAUNCHER_STATUS_REFRESH_MS) {
            bruce_result_t frame = display__begin_frame();
            if (frame == BRUCE_OK) {
                icon_revision = bruce_launcher__draw_status_bar(&theme);
                status_drawn_at = now;
                /* Only the status bar changed: sending the whole screen stutters the pointer. */
                (void)display__present_rect(0, 0, (int16_t)display__width(), (int16_t)bruce_launcher__status_h());
            }
        }

        bruce_input_event_t ev = {0};
        bruce_result_t result = input__read(&ev, 100);
        if (result == BRUCE_ERR_NOT_FOREGROUND) {
            /* Visible in a preview tile: keep looping so the status bar clock stays live. */
            (void)runtime__delay(100);
            if (display__viewport_changed()) last_drawn = -1;
            continue;
        }
        if (result == BRUCE_ERR_TIMEOUT && touch.down && runtime__now() - touch.pressed_ms >= BRUCE_LAUNCHER_HOLD_MS &&
            abs(touch.dx) <= 8 && abs(touch.dy) <= 8) {
            /* Complete a stationary hold without waiting for the finger to lift. */
            ev = (bruce_input_event_t){
                .type = BRUCE_INPUT_TOUCH, .action = BRUCE_INPUT_RELEASE,
                .timestamp_ms = runtime__now(), .x = touch.x + touch.dx, .y = touch.y + touch.dy,
            };
        } else if (result != BRUCE_OK) continue;

        if (ev.type == BRUCE_INPUT_TOUCH) {
            /* A tap opens what's under it, a hold edits it, and a swipe steps. */
            bruce_input_gesture_t gesture = input__touch_gesture(&touch, &ev);
            int32_t code = 0;
            if (gesture == BRUCE_INPUT_GESTURE_HOLD) {
                int target = selected;
                code = bruce_launcher__tap_code(menu, &render, &target, scroll_state, touch.x, touch.y);
                if (code == BRUCE_INPUT_CODE_LEFT) target = bruce_launcher__wrap_index(target - 1, menu->entry_count);
                if (code == BRUCE_INPUT_CODE_RIGHT) target = bruce_launcher__wrap_index(target + 1, menu->entry_count);
                if (code != 0) {
                    selected = target;
                    bruce_launcher__edit_entry(menu, NULL, 0, (size_t)selected);
                    if (s_edit.reload) return 0;
                    last_drawn = -1;
                }
                continue;
            }
            if (gesture == BRUCE_INPUT_GESTURE_TAP) {
                code = bruce_launcher__tap_code(menu, &render, &selected, scroll_state, touch.x, touch.y);
            } else if (gesture == BRUCE_INPUT_GESTURE_SWIPE_LEFT || gesture == BRUCE_INPUT_GESTURE_SWIPE_UP) {
                code = BRUCE_INPUT_CODE_NEXT;
            } else if (gesture == BRUCE_INPUT_GESTURE_SWIPE_RIGHT || gesture == BRUCE_INPUT_GESTURE_SWIPE_DOWN) {
                code = BRUCE_INPUT_CODE_PREV;
            }
            if (code == 0) continue;
            ev = (bruce_input_event_t){.type = BRUCE_INPUT_BUTTON, .action = BRUCE_INPUT_PRESS, .code = code};
        }

        if (ev.action != BRUCE_INPUT_PRESS) continue;

        switch (ev.code) {
            case BRUCE_INPUT_CODE_LEFT:
            case BRUCE_INPUT_CODE_UP:
            case BRUCE_INPUT_CODE_PREV:
            case BRUCE_INPUT_CODE_RIGHT:
            case BRUCE_INPUT_CODE_DOWN:
            case BRUCE_INPUT_CODE_NEXT: {
                if (menu->entry_count == 0) break;

                /* The vertical list and the horizontal carousel both accept
                 * all six codes -- LEFT/UP and RIGHT/DOWN alike mean
                 * "previous"/"next" -- so hardware with only a left/right
                 * pair still drives the list, and vice versa. */
                bool go_previous = ev.code == BRUCE_INPUT_CODE_LEFT || ev.code == BRUCE_INPUT_CODE_UP ||
                                    ev.code == BRUCE_INPUT_CODE_PREV;
                int direction = go_previous ? -1 : 1;
                int previous = selected;
                selected = bruce_launcher__wrap_index(selected + direction, menu->entry_count);

                /* Only the horizontal carousel has icons worth sliding; the
                 * vertical list just scrolls its window and redraws, and a
                 * preview tile its compact view. */
                if (menu->entry_count > 1 && render.layout == BRUCE_LAUNCHER_LAYOUT_CAROUSEL_H &&
                    !bruce_launcher__compact()) {
                    result = bruce_launcher__animate_root_menu(
                        menu, previous, direction, &selected, &theme, &render, &icon_revision
                    );
                    if (result != BRUCE_OK) { return result; }
                    last_drawn = selected;
                } else {
                    last_drawn = -1;
                }
                break;
            }
            case BRUCE_INPUT_CODE_SELECT:
            case BRUCE_INPUT_CODE_BUTTON_A: {
                if (menu->entry_count == 0) { break; }
                if (ev.type != BRUCE_INPUT_TOUCH && ev.timestamp_ms != 0 &&
                    input__wait_long_press(&ev, BRUCE_LAUNCHER_HOLD_MS)) {
                    bruce_launcher__edit_entry(menu, NULL, 0, (size_t)selected);
                    if (s_edit.reload) return 0;
                    last_drawn = -1;
                    break;
                }
                const bruce_launcher_entry_t *entry = &bruce_launcher__menu_entries(menu)[selected];
                if (entry->kind == BRUCE_LAUNCHER_ENTRY_BACK) { return 0; }
                if (entry->kind == BRUCE_LAUNCHER_ENTRY_SUBMENU) {
                    s_edit.rows[0] = (uint8_t)selected;
                    (void)bruce_launcher__run_gui_menu(bruce_launcher__entry_submenu(menu, entry));
                    /* It may have stopped for the settings. */
                    if (s_pending_config != NULL || s_edit.reload) return 0;
                } else {
                    (void)bruce_launcher__run_entry(entry);
                }
                (void)input__flush();
                last_drawn = -1;
                break;
            }
            case BRUCE_INPUT_CODE_BACK:
            case BRUCE_INPUT_CODE_BUTTON_B: return 0;
            default:
                /* Any other printable key starts the command palette, seeded
                 * with the character that opened it, so typing "vnc" from a
                 * cold root menu both opens the palette and filters down to
                 * it in one motion instead of needing a dedicated hotkey. */
                if (ev.type == BRUCE_INPUT_KEY && ev.code >= 0x20 && ev.code <= 0x7e) {
                    bruce_launcher__run_command_palette(menu, (char)ev.code);
                    last_drawn = -1;
                }
                break;
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Terminal menu runner                                                       */
/* -------------------------------------------------------------------------- */

/* Terminal fallback used when the launcher is started without GUI=1. Keeps
 * the original renderer-agnostic dialog__choice() path so serial/terminal
 * usage and the host selftest continue to work. */
static int bruce_launcher__run_terminal_menu(const bruce_launcher_menu_t *menu) {
    const bruce_launcher_entry_t *entries = bruce_launcher__menu_entries(menu);
    bruce_dialog_choice_t *choices =
        (bruce_dialog_choice_t *)memory__calloc((size_t)menu->capacity + 1, sizeof(*choices));
    if (choices == NULL) { return BRUCE_ERR_NO_MEMORY; }

    for (;;) {
        for (int i = 0; i < menu->entry_count; ++i) {
            choices[i].label = bruce_launcher__entry_label(&entries[i]);
            choices[i].value = choices[i].label;
            choices[i].icon_name = entries[i].icon_name;
            choices[i].right_text = NULL;
        }

        choices[menu->entry_count].label = "Back";
        choices[menu->entry_count].value = choices[menu->entry_count].label;
        choices[menu->entry_count].icon_name = NULL;
        choices[menu->entry_count].right_text = NULL;

        size_t choice = 0;
        bruce_result_t choice_result =
            dialog__choice(menu->title, "Select an app", choices, (size_t)menu->entry_count + 1, &choice);

        if (choice_result == BRUCE_ERR_CANCELLED) { break; }
        if (choice_result != BRUCE_OK) {
            stdio__printf("Invalid choice (%d), try again.\n", choice_result);
            continue;
        }

        const bruce_launcher_entry_t *entry = &entries[(int)choice];
        if (entry->kind == BRUCE_LAUNCHER_ENTRY_BACK) { break; }
        if (entry->kind == BRUCE_LAUNCHER_ENTRY_SUBMENU) {
            (void)bruce_launcher__run_terminal_menu(bruce_launcher__entry_submenu(menu, entry));
        } else {
            (void)bruce_launcher__run_entry(entry);
        }
    }

    memory__free(choices);
    return 0;
}

/* -------------------------------------------------------------------------- */
/* Entry point                                                                */
/* -------------------------------------------------------------------------- */

int bruce_launcher_app_main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        stdio__printf("Open the Bruce launcher.\nUsage: bruce_launcher [config ...]\n");
        return BRUCE_OK;
    }

    /* "bruce_launcher config ..." reconfigures how the root menu renders
     * (bruce_launcher_config.c) instead of running the menu itself; routed
     * here rather than through a separate registered app so the render
     * settings stay a private implementation detail of this module, the
     * same way the menu tree parser and icon drawing do. */
    if (argc > 1 && strcmp(argv[1], "config") == 0) {
        return bruce_launcher_config__run(argc - 1, argv + 1);
    }

    bruce_launcher_menu_t *root = bruce_launcher__menu_load();
    if (root == NULL) {
        stdio__printf("Failed to load launcher configuration\n");
        return BRUCE_ERR_INTERNAL;
    }

    int result;
    if (runtime__is_gui_requested()) {
        const bruce_dialog_window_renderer_t window_renderer = {
            .padding_top = BRUCE_LAUNCHER_STATUS_H + 1,
            .padding_right = BRUCE_LAUNCHER_BORDER_PAD + 1,
            .padding_bottom = BRUCE_LAUNCHER_BORDER_PAD + 1,
            .padding_left = BRUCE_LAUNCHER_BORDER_PAD + 1,
            .compact_padding_top = BRUCE_LAUNCHER_COMPACT_HEADER_H + 1,
            .text_size = bruce_launcher__submenu_font_size(),
            .draw_border = bruce_launcher__window_draw_border,
            .draw_status = bruce_launcher__window_draw_status,
            .status_refresh_interval_ms = BRUCE_LAUNCHER_STATUS_REFRESH_MS,
        };
        dialog__set_window_renderer(&window_renderer, NULL);
        memset(&s_edit, 0, sizeof(s_edit));
        for (;;) {
            result = bruce_launcher__run_gui_menu(root);
            if (!bruce_launcher__run_pending_config() && !s_edit.reload) break;
            s_edit.reload = false;
            /* Release the previous read-only tree before loading saved edits. */
            bruce_launcher__menu_free(root);
            root = bruce_launcher__menu_load();
            if (root == NULL) {
                result = BRUCE_ERR_INTERNAL;
                break;
            }
        }
        dialog__set_window_renderer(NULL, NULL);
        s_live_choices.count = 0;
    } else {
        result = bruce_launcher__run_terminal_menu(root);
    }

    bruce_launcher__menu_free(root);
    display__fill_screen(BRUCE_COLOR_BLACK);
    return result;
}
