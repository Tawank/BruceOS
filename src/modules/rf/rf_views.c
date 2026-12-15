#include "rf_views.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/config.h"
#include "core_sdk/input.h"
#include "core_sdk/display.h"
#include "core_sdk/icon.h"

/* Sizes in pixels at UI scale 1; s_scale multiplies them. */
#define RF_VIEWS_TALL_H (180 * s_scale) /* Shorter screens get three tabs. */
#define RF_VIEWS_GAP (2 * s_scale)
#define RF_VIEWS_PAD (6 * s_scale)      /* Left and right of the pulses, so their ends show. */
#define RF_VIEWS_MIN_DBM -110
#define RF_VIEWS_MAX_DBM -30
#define RF_VIEWS_COLUMN_W 2 /* A waterfall column: a bar and a gap. */
#define RF_VIEWS_TAP_PX (8 * s_scale)
#define RF_VIEWS_ZOOM_MAX 64
#define RF_VIEWS_ICON_MAX (20 * s_scale)
#define RF_VIEWS_POSITION_H (3 * s_scale)

/* display__ui_scale(), set by rf_views__init(), lowered while the screen is
 * too short for it: text, rows, the bar and its icons follow it. */
static int s_scale = 1;

static const rf_tab_t RF_VIEWS_TALL_TABS[] = {
    {"Spectrum", "antenna",           {RF_PANEL_SPECTRUM, RF_PANEL_SIGNAL, RF_PANEL_LAST}, 3},
    {"Signal",   "signal-cellular-4", {RF_PANEL_SIGNAL, RF_PANEL_CAPTURES},                2},
};

static const rf_tab_t RF_VIEWS_SHORT_TABS[] = {
    {"Spectrum", "antenna",           {RF_PANEL_SPECTRUM},              1},
    {"Signal",   "signal-cellular-4", {RF_PANEL_SIGNAL, RF_PANEL_LAST}, 2},
    {"Captures", "history",           {RF_PANEL_CAPTURES},              1},
};

/* How much of a tab each panel takes; 0 is one line. */
static const int RF_VIEWS_WEIGHT[RF_PANEL_COUNT] = {
    [RF_PANEL_SPECTRUM] = 3, [RF_PANEL_SIGNAL] = 2, [RF_PANEL_LAST] = 0, [RF_PANEL_CAPTURES] = 3
};

/* ---- Drawing ------------------------------------------------------------- */

static const lv_font_t *rf_views__font(void) { return lvgl__font(s_scale); }
static int32_t rf_views__line_h(void) { return lv_font_get_line_height(rf_views__font()); }
static int32_t rf_views__row_h(void) { return rf_views__line_h() + 2 * s_scale; }

static lv_color_t rf_views__color(uint16_t rgb565) { return lvgl__color(rgb565); }

static void rf_views__rect(lv_layer_t *layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, lv_color_t color) {
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_color = color;
    dsc.bg_opa = LV_OPA_COVER;
    lv_area_t area = {x1, y1, x2, y2};
    lv_draw_rect(layer, &dsc, &area);
}

static void rf_views__text(lv_layer_t *layer, int32_t x, int32_t y, int32_t x2, const char *text, lv_color_t color) {
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.font = rf_views__font();
    dsc.color = color;
    dsc.text = text;
    lv_area_t area = {x, y, x2, y + rf_views__line_h() - 1};
    lv_draw_label(layer, &dsc, &area);
}

/* A signal's strength as 0 to `max` pixels. */
static int32_t rf_views__level(int dbm, int32_t max) {
    if (dbm <= RF_VIEWS_MIN_DBM) return 0;
    if (dbm >= RF_VIEWS_MAX_DBM) return max;
    return (dbm - RF_VIEWS_MIN_DBM) * max / (RF_VIEWS_MAX_DBM - RF_VIEWS_MIN_DBM);
}

/* Keeps `selected` among the `visible` rows from `*first`. */
static void rf_views__scroll(size_t *first, size_t selected, size_t visible, size_t count) {
    if (selected < *first) *first = selected;
    if (selected >= *first + visible) *first = selected - visible + 1;
    if (*first + visible > count) *first = count > visible ? count - visible : 0;
}

static size_t rf_views__visible_rows(const lv_area_t *area, int32_t top) {
    int32_t rows = (area->y2 + 1 - top) / rf_views__row_h();
    return rows > 0 ? (size_t)rows : 1;
}

static void rf_views__row_strength(const rf_views_t *views, lv_layer_t *layer, size_t row, int32_t x1, int32_t x2,
                                   int32_t y, lv_color_t color) {
    const rf_model_t *model = views->model;
    int32_t height = rf_views__row_h() - 2;
    int32_t bottom = y + height;
    if (!views->waterfall) {
        int32_t text_w = lv_text_get_width("-000", 4, rf_views__font(), 0) + 2;
        int32_t length = rf_views__level(model->dbm[row], x2 - x1 - text_w);
        if (length > 0) rf_views__rect(layer, x1, y + 2, x1 + length - 1, bottom - 1, color);
        rf_views__text(layer, x2 - text_w + 2, y + 1, x2, views->row_dbm[row], color);
        return;
    }
    /* Newest on the right; each column one sweep. */
    int32_t columns = (x2 - x1 + 1) / RF_VIEWS_COLUMN_W;
    if (columns > RF_MODEL_HISTORY) columns = RF_MODEL_HISTORY;
    for (int32_t c = 0; c < columns; ++c) {
        size_t index = (model->history_head + RF_MODEL_HISTORY - (size_t)columns + (size_t)c) % RF_MODEL_HISTORY;
        int32_t level = rf_views__level(model->history[row][index], height);
        int32_t x = x2 - (columns - c) * RF_VIEWS_COLUMN_W + 1;
        if (level > 0) rf_views__rect(layer, x, bottom - level, x, bottom - 1, color);
    }
}

static void rf_views__draw_spectrum(lv_event_t *event) {
    rf_views_t *views = lv_event_get_user_data(event);
    const rf_model_t *model = views->model;
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t area;
    lv_obj_get_content_coords(lv_event_get_current_target(event), &area);
    lv_color_t primary = rf_views__color(config__get_color_primary());
    lv_color_t background = rf_views__color(config__get_color_background());
    lv_color_t text = rf_views__color(config__get_color_text());

    rf_views__text(layer, area.x1, area.y1, area.x2, views->spectrum_title,
                   rf_views__color(config__get_color_text_muted()));

    int32_t top = area.y1 + rf_views__row_h();
    size_t visible = rf_views__visible_rows(&area, top);
    rf_views__scroll(&views->spectrum_first, model->listening, visible, model->rows);
    int32_t label_w = lv_text_get_width("000.000", 7, rf_views__font(), 0) + 4;
    for (size_t r = 0; r < visible && views->spectrum_first + r < model->rows; ++r) {
        size_t row = views->spectrum_first + r;
        int32_t y = top + (int32_t)r * rf_views__row_h();
        bool listening = row == model->listening;
        lv_color_t color = listening ? background : text;
        if (listening) rf_views__rect(layer, area.x1, y, area.x2, y + rf_views__row_h() - 1, primary);
        rf_views__text(layer, area.x1 + 1, y + 1, area.x1 + label_w, views->row_khz[row], color);
        rf_views__row_strength(views, layer, row, area.x1 + label_w, area.x2 - 1, y, listening ? background : primary);
    }
}

static uint32_t rf_views__total_us(const bruce_rf_burst_t *burst) {
    uint32_t total = 0;
    for (size_t i = 0; i < burst->count; ++i) total += (uint32_t)abs(burst->pulses[i]);
    return total;
}

/* The signal panel's scale: us per pixel, and the pulses' width in pixels. */
static float rf_views__us_per_px(const rf_views_t *views, uint32_t total_us, int32_t *out_width) {
    lv_area_t area = {0};
    if (views->panels[RF_PANEL_SIGNAL] != NULL) lv_obj_get_content_coords(views->panels[RF_PANEL_SIGNAL], &area);
    int32_t width = lv_area_get_width(&area) - 2 * RF_VIEWS_PAD;
    if (width < 1) width = 1;
    if (out_width != NULL) *out_width = width;
    return (float)total_us / (float)width / (float)views->zoom;
}

static void rf_views__clamp(rf_views_t *views) {
    const rf_capture_t *capture = rf_model__selected(views->model);
    uint32_t total = capture != NULL ? rf_views__total_us(&capture->burst) : 0;
    int32_t width = 0;
    uint32_t visible = (uint32_t)(rf_views__us_per_px(views, total, &width) * (float)width);
    uint32_t last = total > visible ? total - visible : 0;
    if (views->offset_us > last) views->offset_us = last;
}

/* What the pulses do within [t0, t1): 1 on, 0 off, 2 both, -1 past their end. */
static int rf_views__state(const bruce_rf_burst_t *burst, size_t *cursor, uint32_t *cursor_us, uint32_t t0, uint32_t t1) {
    while (*cursor < burst->count && *cursor_us + (uint32_t)abs(burst->pulses[*cursor]) <= t0) {
        *cursor_us += (uint32_t)abs(burst->pulses[*cursor]);
        (*cursor)++;
    }
    if (*cursor >= burst->count) return -1;
    bool on = false, off = false;
    uint32_t start = *cursor_us;
    for (size_t i = *cursor; i < burst->count && start < t1; ++i) {
        if (burst->pulses[i] > 0) on = true;
        else off = true;
        start += (uint32_t)abs(burst->pulses[i]);
    }
    return on && off ? 2 : on ? 1 : 0;
}

/* The pulses as a square wave, one pixel column at a time so a whole
 * burst costs no more than the panel is wide. */
static void rf_views__draw_wave(const rf_views_t *views, lv_layer_t *layer, const bruce_rf_burst_t *burst,
                                const lv_area_t *area, int32_t high, int32_t low, lv_color_t color) {
    uint32_t total = rf_views__total_us(burst);
    int32_t width = 0;
    float us_per_px = rf_views__us_per_px(views, total, &width);
    int32_t x0 = area->x1 + RF_VIEWS_PAD;
    size_t cursor = 0;
    uint32_t cursor_us = 0;
    int previous = -1;
    for (int32_t x = 0; x < width; ++x) {
        uint32_t t0 = views->offset_us + (uint32_t)((float)x * us_per_px);
        uint32_t t1 = views->offset_us + (uint32_t)((float)(x + 1) * us_per_px);
        int state = rf_views__state(burst, &cursor, &cursor_us, t0, t1 > t0 ? t1 : t0 + 1);
        if (state < 0) break;
        int32_t px = x0 + x;
        if (state == 2 || (previous >= 0 && previous != state)) rf_views__rect(layer, px, high, px, low, color);
        else rf_views__rect(layer, px, state == 1 ? high : low, px, state == 1 ? high : low, color);
        previous = state;
    }
}

/* Where the view is within the capture: its start, middle or end. */
static void rf_views__draw_position(const rf_views_t *views, lv_layer_t *layer, const bruce_rf_burst_t *burst,
                                    const lv_area_t *area, lv_color_t muted, lv_color_t primary) {
    uint32_t total = rf_views__total_us(burst);
    int32_t width = 0;
    float us_per_px = rf_views__us_per_px(views, total, &width);
    int32_t x0 = area->x1 + RF_VIEWS_PAD, y = area->y2 - RF_VIEWS_POSITION_H + 1;
    rf_views__rect(layer, x0, y + 1, x0 + width - 1, y + 1, muted);
    if (total == 0 || views->zoom == 1) return;
    int32_t from = (int32_t)((uint64_t)views->offset_us * (uint64_t)width / total);
    int32_t length = (int32_t)((uint64_t)(us_per_px * (float)width) * (uint64_t)width / total);
    rf_views__rect(layer, x0 + from, y, x0 + from + (length > 1 ? length : 1) - 1, area->y2, primary);
}

static void rf_views__draw_signal(lv_event_t *event) {
    rf_views_t *views = lv_event_get_user_data(event);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t area;
    lv_obj_get_content_coords(lv_event_get_current_target(event), &area);
    lv_color_t muted = rf_views__color(config__get_color_text_muted());
    lv_color_t primary = rf_views__color(config__get_color_primary());
    const rf_capture_t *capture = rf_model__selected(views->model);
    rf_views__text(layer, area.x1, area.y1, area.x2, views->signal_title,
                   capture != NULL ? rf_views__color(config__get_color_text()) : muted);
    if (capture == NULL) return;
    rf_views__text(layer, area.x1, area.y1 + rf_views__line_h(), area.x2, views->signal_detail, muted);
    int32_t high = area.y1 + 2 * rf_views__line_h() + 2;
    int32_t low = area.y2 - RF_VIEWS_POSITION_H - 2;
    if (low - high < 4) return;
    rf_views__draw_wave(views, layer, &capture->burst, &area, high, low, primary);
    rf_views__draw_position(views, layer, &capture->burst, &area, muted, primary);
}

static void rf_views__draw_captures(lv_event_t *event) {
    rf_views_t *views = lv_event_get_user_data(event);
    const rf_model_t *model = views->model;
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t area;
    lv_obj_get_content_coords(lv_event_get_current_target(event), &area);
    lv_color_t text = rf_views__color(config__get_color_text());
    rf_views__text(layer, area.x1, area.y1, area.x2, views->captures_title,
                   rf_views__color(config__get_color_text_muted()));
    int32_t top = area.y1 + rf_views__row_h();
    size_t visible = rf_views__visible_rows(&area, top);
    rf_views__scroll(&views->captures_first, model->capture_selected, visible, model->capture_count);
    for (size_t r = 0; r < visible && views->captures_first + r < model->capture_count; ++r) {
        size_t index = views->captures_first + r;
        int32_t y = top + (int32_t)r * rf_views__row_h();
        bool selected = index == model->capture_selected;
        if (selected) {
            rf_views__rect(layer, area.x1, y, area.x2, y + rf_views__row_h() - 1,
                           rf_views__color(config__get_color_primary()));
        }
        rf_views__text(layer, area.x1 + 1, y + 1, area.x2, views->captures[index],
                       selected ? rf_views__color(config__get_color_background()) : text);
    }
}

static void rf_views__draw_last(lv_event_t *event) {
    rf_views_t *views = lv_event_get_user_data(event);
    lv_area_t area;
    lv_obj_get_content_coords(lv_event_get_current_target(event), &area);
    rf_views__text(lv_event_get_layer(event), area.x1, area.y1, area.x2, views->last,
                   rf_views__color(config__get_color_text()));
}

/* ---- Touch --------------------------------------------------------------- */

static lv_point_t rf_views__point(void) {
    lv_point_t point = {0};
    lv_indev_t *indev = lv_indev_active();
    if (indev != NULL) lv_indev_get_point(indev, &point);
    return point;
}

/* The row under a tap; `count` when none. */
static size_t rf_views__tapped_row(lv_event_t *event, size_t first, size_t count) {
    lv_area_t area;
    lv_obj_get_content_coords(lv_event_get_current_target(event), &area);
    int32_t row = (rf_views__point().y - area.y1 - rf_views__row_h()) / rf_views__row_h();
    if (rf_views__point().y < area.y1 + rf_views__row_h() || first + (size_t)row >= count) return count;
    return first + (size_t)row;
}

static void rf_views__spectrum_clicked(lv_event_t *event) {
    rf_views_t *views = lv_event_get_user_data(event);
    size_t row = rf_views__tapped_row(event, views->spectrum_first, views->model->rows);
    if (row == views->model->rows) return;
    views->action = RF_ACTION_LISTEN;
    views->arg = (int)row;
}

static void rf_views__captures_clicked(lv_event_t *event) {
    rf_views_t *views = lv_event_get_user_data(event);
    size_t index = rf_views__tapped_row(event, views->captures_first, views->model->capture_count);
    if (index == views->model->capture_count) return;
    views->action = RF_ACTION_CAPTURE;
    views->arg = (int)index;
}

/* A drag pans the pulses; a tap shows them whole again. */
static void rf_views__signal_touched(lv_event_t *event) {
    rf_views_t *views = lv_event_get_user_data(event);
    int32_t x = rf_views__point().x;
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        views->press_x = views->drag_x = x;
        views->panning = false;
    } else if (code == LV_EVENT_PRESSING) {
        if (abs(x - views->press_x) > RF_VIEWS_TAP_PX) views->panning = true;
        if (views->panning) rf_views__pan(views, views->drag_x - x);
        views->drag_x = x;
    } else if (code == LV_EVENT_RELEASED && !views->panning) {
        rf_views__fit(views);
    }
}

/* The bar's slots: the tabs, then on touch the menu and Close (keys have
 * Select and Back for those). */
static size_t rf_views__slots(const rf_views_t *views) {
    return views->tab_count + (input__has_touch() ? 2 : 0);
}

static void rf_views__bar_clicked(lv_event_t *event) {
    rf_views_t *views = lv_event_get_user_data(event);
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_current_target(event), &area);
    size_t slots = rf_views__slots(views);
    int32_t slot = (rf_views__point().x - area.x1) * (int32_t)slots / lv_area_get_width(&area);
    if (slot < 0 || (size_t)slot >= slots) return;
    if ((size_t)slot < views->tab_count) {
        views->action = RF_ACTION_TAB;
        views->arg = slot;
    } else {
        views->action = (size_t)slot == views->tab_count ? RF_ACTION_MENU : RF_ACTION_CLOSE;
    }
}

/* ---- The bar ------------------------------------------------------------- */

/* A built-in icon scaled to `size`, as runs of pixels: rectangles keep the
 * draw shallower than an image would. */
static void rf_views__icon(lv_layer_t *layer, const char *name, int32_t x, int32_t y, int32_t size, lv_color_t color) {
    const bruce_icon_t *icon = icon__get(name);
    if (icon == NULL) return;
    uint32_t row_bytes = (icon->width + 7u) / 8u;
    for (int32_t py = 0; py < size; ++py) {
        uint32_t sy = (uint32_t)py * icon->height / (uint32_t)size;
        int32_t run = -1;
        for (int32_t px = 0; px <= size; ++px) {
            uint32_t sx = (uint32_t)px * icon->width / (uint32_t)size;
            bool set = px < size && (icon->bits[sy * row_bytes + sx / 8u] & (0x80u >> (sx % 8u)));
            if (set && run < 0) run = px;
            if (!set && run >= 0) {
                rf_views__rect(layer, x + run, y + py, x + px - 1, y + py, color);
                run = -1;
            }
        }
    }
}

static void rf_views__draw_bar(lv_event_t *event) {
    static const char *const extra_labels[] = {"Menu", "Close"};
    static const char *const extra_icons[] = {"cog", "close"};
    rf_views_t *views = lv_event_get_user_data(event);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_current_target(event), &area);
    bool tall = views->tabs == RF_VIEWS_TALL_TABS;
    size_t slots = rf_views__slots(views);
    int32_t width = lv_area_get_width(&area), height = lv_area_get_height(&area) - RF_VIEWS_GAP;
    int32_t icon = height - 4 * s_scale - (tall ? rf_views__line_h() : 0);
    if (icon > RF_VIEWS_ICON_MAX) icon = RF_VIEWS_ICON_MAX;
    for (size_t i = 0; i < slots; ++i) {
        bool tab = i < views->tab_count;
        bool current = tab && i == views->tab;
        int32_t x1 = area.x1 + width * (int32_t)i / (int32_t)slots + RF_VIEWS_GAP / 2;
        int32_t x2 = area.x1 + width * (int32_t)(i + 1) / (int32_t)slots - RF_VIEWS_GAP / 2 - 1;
        lv_color_t fill = rf_views__color(current ? config__get_color_primary() : config__get_color_surface());
        lv_color_t ink = rf_views__color(current ? config__get_color_background() : config__get_color_text());
        rf_views__rect(layer, x1, area.y1, x2, area.y1 + height - 1, fill);
        const char *name = tab ? views->tabs[i].icon : extra_icons[i - views->tab_count];
        int32_t top = area.y1 + 2 * s_scale;
        rf_views__icon(layer, name, (x1 + x2 + 1 - icon) / 2, top, icon, ink);
        if (!tall) continue;
        lv_draw_label_dsc_t label;
        lv_draw_label_dsc_init(&label);
        label.font = rf_views__font();
        label.color = ink;
        label.align = LV_TEXT_ALIGN_CENTER;
        label.text = tab ? views->tabs[i].label : extra_labels[i - views->tab_count];
        lv_area_t text = {x1, top + icon + 1, x2, top + icon + rf_views__line_h()};
        lv_draw_label(layer, &label, &text);
    }
}

/* ---- Building ------------------------------------------------------------ */

/* Panels and bar sit right on the screen, placed by hand: each level of
 * nesting costs LVGL's renderer stack, and the app has little. */
static lv_obj_t *rf_views__plain(lv_obj_t *screen, int32_t x, int32_t y, int32_t w, int32_t h) {
    lv_obj_t *obj = lv_obj_create(screen);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    return obj;
}

static int32_t rf_views__fixed_h(rf_panel_t panel, bool first) {
    return RF_VIEWS_WEIGHT[panel] > 0 ? 0 : rf_views__line_h() + 2 * RF_VIEWS_GAP + (first ? 0 : 1);
}

static void rf_views__add_panel(rf_views_t *views, lv_obj_t *screen, rf_panel_t panel, bool first, int32_t y,
                                int32_t h) {
    static const lv_event_cb_t draw[RF_PANEL_COUNT] = {
        [RF_PANEL_SPECTRUM] = rf_views__draw_spectrum, [RF_PANEL_SIGNAL] = rf_views__draw_signal,
        [RF_PANEL_LAST] = rf_views__draw_last,         [RF_PANEL_CAPTURES] = rf_views__draw_captures,
    };
    lv_obj_t *obj = rf_views__plain(screen, RF_VIEWS_GAP, y, views->width - 2 * RF_VIEWS_GAP, h);
    if (!first) {
        lv_obj_set_style_border_side(obj, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(obj, 1, 0);
        lv_obj_set_style_border_color(obj, rf_views__color(config__get_color_border()), 0);
        lv_obj_set_style_pad_top(obj, RF_VIEWS_GAP, 0);
    }
    lv_obj_add_event_cb(obj, draw[panel], LV_EVENT_DRAW_MAIN, views);
    if (panel == RF_PANEL_SPECTRUM) lv_obj_add_event_cb(obj, rf_views__spectrum_clicked, LV_EVENT_CLICKED, views);
    if (panel == RF_PANEL_CAPTURES) lv_obj_add_event_cb(obj, rf_views__captures_clicked, LV_EVENT_CLICKED, views);
    if (panel == RF_PANEL_SIGNAL) lv_obj_add_event_cb(obj, rf_views__signal_touched, LV_EVENT_ALL, views);
    views->panels[panel] = obj;
}

/* The tab's panels share the height above the bar by their weights. */
static void rf_views__build(rf_views_t *views) {
    lv_obj_t *screen = lv_screen_active();
    lv_obj_clean(screen);
    memset(views->panels, 0, sizeof(views->panels));
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    bool tall = views->tabs == RF_VIEWS_TALL_TABS;
    int32_t bar_h = (tall ? 34 : 22) * s_scale;
    const rf_tab_t *tab = &views->tabs[views->tab];
    int32_t space = views->height - bar_h - RF_VIEWS_GAP, weights = 0;
    for (size_t i = 0; i < tab->panel_count; ++i) {
        space -= rf_views__fixed_h(tab->panels[i], i == 0);
        weights += RF_VIEWS_WEIGHT[tab->panels[i]];
    }
    int32_t y = RF_VIEWS_GAP;
    for (size_t i = 0; i < tab->panel_count; ++i) {
        rf_panel_t panel = tab->panels[i];
        int32_t h = rf_views__fixed_h(panel, i == 0);
        if (h == 0) h = weights > 0 ? space * RF_VIEWS_WEIGHT[panel] / weights : space;
        rf_views__add_panel(views, screen, panel, i == 0, y, h);
        y += h;
    }
    lv_obj_t *bar = rf_views__plain(screen, RF_VIEWS_GAP, views->height - bar_h, views->width - 2 * RF_VIEWS_GAP, bar_h);
    lv_obj_add_event_cb(bar, rf_views__draw_bar, LV_EVENT_DRAW_MAIN, views);
    lv_obj_add_event_cb(bar, rf_views__bar_clicked, LV_EVENT_CLICKED, views);
    views->built = true;
    views->built_tab = views->tab;
}

void rf_views__init(rf_views_t *views, const rf_model_t *model, int16_t height) {
    memset(views, 0, sizeof(*views));
    views->model = model;
    views->zoom = 1;
    /* A short screen first drops to three tabs, then to a smaller scale. */
    s_scale = display__ui_scale();
    while (s_scale > 1 && height < 120 * s_scale) s_scale--;
    bool tall = height >= RF_VIEWS_TALL_H;
    views->tabs = tall ? RF_VIEWS_TALL_TABS : RF_VIEWS_SHORT_TABS;
    views->tab_count = tall ? sizeof(RF_VIEWS_TALL_TABS) / sizeof(RF_VIEWS_TALL_TABS[0])
                            : sizeof(RF_VIEWS_SHORT_TABS) / sizeof(RF_VIEWS_SHORT_TABS[0]);
}

static void rf_views__update_signal_text(rf_views_t *views) {
    const rf_capture_t *capture = rf_model__selected(views->model);
    if (capture == NULL) {
        char khz[12];
        rf_model__format_khz(rf_model__khz(views->model), khz, sizeof(khz));
        snprintf(views->signal_title, sizeof(views->signal_title), "Waiting for a signal on %s MHz", khz);
        views->signal_detail[0] = '\0';
        return;
    }
    const bruce_rf_burst_t *burst = &capture->burst;
    rf_model__describe(capture, views->signal_title, sizeof(views->signal_title));
    if (burst->decoded) {
        snprintf(views->signal_detail, sizeof(views->signal_detail), "%.*s, %d dBm", (int)sizeof(burst->code.details),
                 burst->code.details, burst->rssi_dbm);
    } else {
        snprintf(views->signal_detail, sizeof(views->signal_detail), "%u pulses, %d dBm", (unsigned)burst->count,
                 burst->rssi_dbm);
    }
}

static void rf_views__update_text(rf_views_t *views) {
    const rf_model_t *model = views->model;
    char khz[12];
    rf_model__format_khz(rf_model__khz(model), khz, sizeof(khz));
    snprintf(views->spectrum_title, sizeof(views->spectrum_title), "Listening %s MHz%s", khz,
             model->follow ? ", follow" : "");
    for (size_t i = 0; i < model->rows; ++i) {
        rf_model__format_khz(model->khz[i], views->row_khz[i], sizeof(views->row_khz[i]));
        snprintf(views->row_dbm[i], sizeof(views->row_dbm[i]), "%4d", model->dbm[i]);
    }
    rf_views__update_signal_text(views);
    size_t marked = rf_model__marked_count(model);
    char *title = views->captures_title;
    size_t title_size = sizeof(views->captures_title);
    unsigned count = (unsigned)model->capture_count;
    if (count == 0) snprintf(title, title_size, "No captures yet");
    else if (marked == 0) snprintf(title, title_size, "Captures (%u)", count);
    else snprintf(title, title_size, "Captures (%u, %u selected)", count, (unsigned)marked);
    char line[RF_VIEWS_LINE_MAX];
    for (size_t i = 0; i < model->capture_count; ++i) {
        rf_model__describe(&model->captures[i], line, sizeof(line));
        snprintf(views->captures[i], sizeof(views->captures[i]), "%s%.*s", model->captures[i].marked ? "* " : "",
                 (int)(sizeof(views->captures[i]) - 3), line);
    }
    if (model->capture_count > 0) rf_model__describe(&model->captures[0], line, sizeof(line));
    snprintf(views->last, sizeof(views->last), "Last: %.*s", (int)(sizeof(views->last) - 7),
             model->capture_count > 0 ? line : "none yet");
}

void rf_views__show(rf_views_t *views) {
    rf_views__update_text(views);
    int16_t width = (int16_t)display__width(), height = (int16_t)display__height();
    if (views->built && views->built_tab == views->tab && views->width == width && views->height == height) return;
    views->width = width;
    views->height = height;
    rf_views__build(views);
}

bool rf_views__has(const rf_views_t *views, rf_panel_t panel) { return views->panels[panel] != NULL; }

void rf_views__refresh(rf_views_t *views, rf_panel_t panel) {
    if (views->panels[panel] != NULL) lv_obj_invalidate(views->panels[panel]);
}

void rf_views__fit(rf_views_t *views) {
    views->zoom = 1;
    views->offset_us = 0;
    rf_views__refresh(views, RF_PANEL_SIGNAL);
}

/* Keeps the middle of the view where it was. */
void rf_views__zoom(rf_views_t *views, bool in) {
    const rf_capture_t *capture = rf_model__selected(views->model);
    if (capture == NULL) return;
    int32_t width = 0;
    float before = rf_views__us_per_px(views, rf_views__total_us(&capture->burst), &width);
    uint32_t middle = views->offset_us + (uint32_t)(before * (float)width / 2.0f);
    if (in && views->zoom < RF_VIEWS_ZOOM_MAX) views->zoom *= 2;
    if (!in && views->zoom > 1) views->zoom /= 2;
    float after = rf_views__us_per_px(views, rf_views__total_us(&capture->burst), &width);
    uint32_t half = (uint32_t)(after * (float)width / 2.0f);
    views->offset_us = middle > half ? middle - half : 0;
    rf_views__clamp(views);
    rf_views__refresh(views, RF_PANEL_SIGNAL);
}

void rf_views__pan(rf_views_t *views, int32_t px) {
    const rf_capture_t *capture = rf_model__selected(views->model);
    if (capture == NULL || views->zoom == 1) return;
    float us = rf_views__us_per_px(views, rf_views__total_us(&capture->burst), NULL) * (float)px;
    if (us < 0 && (uint32_t)-us > views->offset_us) views->offset_us = 0;
    else views->offset_us = (uint32_t)((float)views->offset_us + us);
    rf_views__clamp(views);
    rf_views__refresh(views, RF_PANEL_SIGNAL);
}
