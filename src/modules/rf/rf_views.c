#include "rf_views.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/config.h"
#include "core_sdk/display.h"

#define RF_VIEWS_TALL_H 180 /* Shorter screens get three tabs. */
#define RF_VIEWS_GAP 2
#define RF_VIEWS_PAD 6      /* Left and right of the pulses, so their ends show. */
#define RF_VIEWS_MIN_DBM -110
#define RF_VIEWS_MAX_DBM -30
#define RF_VIEWS_COLUMN_W 2 /* A waterfall column: a bar and a gap. */
#define RF_VIEWS_TAP_PX 8
#define RF_VIEWS_ZOOM_MAX 64
#define RF_VIEWS_ICON_MAX 20
#define RF_VIEWS_POSITION_H 3
#define RF_VIEWS_LINE_MAX 96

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

static int32_t rf_views__line_h(void) { return lv_font_get_line_height(lvgl__font(1)); }
static int32_t rf_views__row_h(void) { return rf_views__line_h() + 2; }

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
    dsc.font = lvgl__font(1);
    dsc.color = color;
    dsc.text = text;
    dsc.text_local = 1;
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
        char dbm[8];
        snprintf(dbm, sizeof(dbm), "%4d", model->dbm[row]);
        int32_t text_w = lv_text_get_width("-000", 4, lvgl__font(1), 0) + 2;
        int32_t length = rf_views__level(model->dbm[row], x2 - x1 - text_w);
        if (length > 0) rf_views__rect(layer, x1, y + 2, x1 + length - 1, bottom - 1, color);
        rf_views__text(layer, x2 - text_w + 2, y + 1, x2, dbm, color);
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

    char khz[12], line[48];
    rf_model__format_khz(rf_model__khz(model), khz, sizeof(khz));
    snprintf(line, sizeof(line), "Listening %s MHz%s", khz, model->follow ? ", follow" : "");
    rf_views__text(layer, area.x1, area.y1, area.x2, line, rf_views__color(config__get_color_text_muted()));

    int32_t top = area.y1 + rf_views__row_h();
    size_t visible = rf_views__visible_rows(&area, top);
    rf_views__scroll(&views->spectrum_first, model->listening, visible, model->rows);
    int32_t label_w = lv_text_get_width("000.000", 7, lvgl__font(1), 0) + 4;
    for (size_t r = 0; r < visible && views->spectrum_first + r < model->rows; ++r) {
        size_t row = views->spectrum_first + r;
        int32_t y = top + (int32_t)r * rf_views__row_h();
        bool listening = row == model->listening;
        lv_color_t color = listening ? background : text;
        if (listening) rf_views__rect(layer, area.x1, y, area.x2, y + rf_views__row_h() - 1, primary);
        rf_model__format_khz(model->khz[row], khz, sizeof(khz));
        rf_views__text(layer, area.x1 + 1, y + 1, area.x1 + label_w, khz, color);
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
    char line[RF_VIEWS_LINE_MAX];
    if (capture == NULL) {
        char khz[12];
        rf_model__format_khz(rf_model__khz(views->model), khz, sizeof(khz));
        snprintf(line, sizeof(line), "Waiting for a signal on %s MHz", khz);
        rf_views__text(layer, area.x1, area.y1, area.x2, line, muted);
        return;
    }
    const bruce_rf_burst_t *burst = &capture->burst;
    rf_model__describe(capture, line, sizeof(line));
    rf_views__text(layer, area.x1, area.y1, area.x2, line, rf_views__color(config__get_color_text()));
    if (burst->decoded) {
        snprintf(line, sizeof(line), "%s, %d dBm", burst->code.details, burst->rssi_dbm);
    } else {
        snprintf(line, sizeof(line), "%u pulses, %d dBm", (unsigned)burst->count, burst->rssi_dbm);
    }
    rf_views__text(layer, area.x1, area.y1 + rf_views__line_h(), area.x2, line, muted);
    int32_t high = area.y1 + 2 * rf_views__line_h() + 2;
    int32_t low = area.y2 - RF_VIEWS_POSITION_H - 2;
    if (low - high < 4) return;
    rf_views__draw_wave(views, layer, burst, &area, high, low, primary);
    rf_views__draw_position(views, layer, burst, &area, muted, primary);
}

static void rf_views__draw_captures(lv_event_t *event) {
    rf_views_t *views = lv_event_get_user_data(event);
    const rf_model_t *model = views->model;
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t area;
    lv_obj_get_content_coords(lv_event_get_current_target(event), &area);
    lv_color_t text = rf_views__color(config__get_color_text());
    char line[RF_VIEWS_LINE_MAX];
    snprintf(line, sizeof(line), model->capture_count == 0 ? "No captures yet" : "Captures (%u)",
             (unsigned)model->capture_count);
    rf_views__text(layer, area.x1, area.y1, area.x2, line, rf_views__color(config__get_color_text_muted()));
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
        rf_model__describe(&model->captures[index], line, sizeof(line));
        rf_views__text(layer, area.x1 + 1, y + 1, area.x2,
                       line, selected ? rf_views__color(config__get_color_background()) : text);
    }
}

static void rf_views__draw_last(lv_event_t *event) {
    rf_views_t *views = lv_event_get_user_data(event);
    lv_area_t area;
    lv_obj_get_content_coords(lv_event_get_current_target(event), &area);
    char line[RF_VIEWS_LINE_MAX] = "Last: none yet";
    if (views->model->capture_count > 0) {
        char what[RF_VIEWS_LINE_MAX - 8];
        rf_model__describe(&views->model->captures[0], what, sizeof(what));
        snprintf(line, sizeof(line), "Last: %s", what);
    }
    rf_views__text(lv_event_get_layer(event), area.x1, area.y1, area.x2, line,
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

static void rf_views__bar_clicked(lv_event_t *event) {
    rf_views_t *views = lv_event_get_user_data(event);
    int32_t packed = (int32_t)(intptr_t)lv_obj_get_user_data(lv_event_get_current_target(event));
    views->action = (rf_action_t)(packed >> 8);
    views->arg = packed & 0xFF;
}

/* ---- Building ------------------------------------------------------------ */

static lv_obj_t *rf_views__box(lv_obj_t *parent, lv_flex_flow_t flow) {
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_set_flex_flow(box, flow);
    lv_obj_set_style_pad_gap(box, RF_VIEWS_GAP, 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    return box;
}

static void rf_views__add_panel(rf_views_t *views, lv_obj_t *parent, rf_panel_t panel, bool first) {
    static const lv_event_cb_t draw[RF_PANEL_COUNT] = {
        [RF_PANEL_SPECTRUM] = rf_views__draw_spectrum, [RF_PANEL_SIGNAL] = rf_views__draw_signal,
        [RF_PANEL_LAST] = rf_views__draw_last,         [RF_PANEL_CAPTURES] = rf_views__draw_captures,
    };
    lv_obj_t *obj = rf_views__box(parent, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_width(obj, LV_PCT(100));
    if (RF_VIEWS_WEIGHT[panel] > 0) lv_obj_set_flex_grow(obj, (uint8_t)RF_VIEWS_WEIGHT[panel]);
    else lv_obj_set_height(obj, rf_views__line_h() + 2 * RF_VIEWS_GAP + (first ? 0 : 1));
    if (!first) {
        lv_obj_set_style_border_side(obj, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(obj, 1, 0);
        lv_obj_set_style_border_color(obj, rf_views__color(config__get_color_border()), 0);
        lv_obj_set_style_pad_top(obj, RF_VIEWS_GAP, 0);
    }
    lv_obj_add_event_cb(obj, draw[panel], LV_EVENT_DRAW_MAIN, views);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    if (panel == RF_PANEL_SPECTRUM) lv_obj_add_event_cb(obj, rf_views__spectrum_clicked, LV_EVENT_CLICKED, views);
    if (panel == RF_PANEL_CAPTURES) lv_obj_add_event_cb(obj, rf_views__captures_clicked, LV_EVENT_CLICKED, views);
    if (panel == RF_PANEL_SIGNAL) lv_obj_add_event_cb(obj, rf_views__signal_touched, LV_EVENT_ALL, views);
    views->panels[panel] = obj;
}

static void rf_views__add_button(rf_views_t *views, lv_obj_t *bar, const char *label, const char *icon, int32_t h,
                                 rf_action_t action, int arg, bool checked) {
    lv_obj_t *button = lv_button_create(bar);
    lv_obj_set_height(button, h);
    lv_obj_set_flex_grow(button, 1);
    lv_obj_set_flex_flow(button, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(button, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(button, 1, 0);
    int32_t size = h - 4 - (label != NULL ? rf_views__line_h() : 0);
    lvgl__icon_create(button, icon, size > RF_VIEWS_ICON_MAX ? RF_VIEWS_ICON_MAX : size);
    if (label != NULL) lv_label_set_text(lv_label_create(button), label);
    if (checked) lv_obj_add_state(button, LV_STATE_CHECKED);
    lv_obj_set_user_data(button, (void *)(intptr_t)(((int32_t)action << 8) | (arg & 0xFF)));
    lv_obj_add_event_cb(button, rf_views__bar_clicked, LV_EVENT_CLICKED, views);
}

/* The tabs, the menu and Close, with labels when there's room. */
static void rf_views__add_bar(rf_views_t *views, lv_obj_t *screen, bool tall) {
    int32_t h = tall ? 34 : 22;
    lv_obj_t *bar = rf_views__box(screen, LV_FLEX_FLOW_ROW);
    lv_obj_set_size(bar, LV_PCT(100), h);
    lv_obj_set_style_pad_hor(bar, RF_VIEWS_GAP, 0);
    lv_obj_set_style_pad_bottom(bar, RF_VIEWS_GAP, 0);
    for (size_t i = 0; i < views->tab_count; ++i) {
        rf_views__add_button(views, bar, tall ? views->tabs[i].label : NULL, views->tabs[i].icon, h - RF_VIEWS_GAP,
                             RF_ACTION_TAB, (int)i, i == views->tab);
    }
    rf_views__add_button(views, bar, tall ? "Menu" : NULL, "cog", h - RF_VIEWS_GAP, RF_ACTION_MENU, 0, false);
    rf_views__add_button(views, bar, tall ? "Close" : NULL, "close", h - RF_VIEWS_GAP, RF_ACTION_CLOSE, 0, false);
}

static void rf_views__build(rf_views_t *views) {
    lv_obj_t *screen = lv_screen_active();
    lv_obj_clean(screen);
    memset(views->panels, 0, sizeof(views->panels));
    lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_set_style_pad_gap(screen, 0, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *content = rf_views__box(screen, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_width(content, LV_PCT(100));
    lv_obj_set_flex_grow(content, 1);
    lv_obj_set_style_pad_all(content, RF_VIEWS_GAP, 0);
    const rf_tab_t *tab = &views->tabs[views->tab];
    for (size_t i = 0; i < tab->panel_count; ++i) rf_views__add_panel(views, content, tab->panels[i], i == 0);
    rf_views__add_bar(views, screen, views->tabs == RF_VIEWS_TALL_TABS);
    views->built = true;
    views->built_tab = views->tab;
}

void rf_views__init(rf_views_t *views, const rf_model_t *model, int16_t height) {
    memset(views, 0, sizeof(*views));
    views->model = model;
    views->zoom = 1;
    bool tall = height >= RF_VIEWS_TALL_H;
    views->tabs = tall ? RF_VIEWS_TALL_TABS : RF_VIEWS_SHORT_TABS;
    views->tab_count = tall ? sizeof(RF_VIEWS_TALL_TABS) / sizeof(RF_VIEWS_TALL_TABS[0])
                            : sizeof(RF_VIEWS_SHORT_TABS) / sizeof(RF_VIEWS_SHORT_TABS[0]);
}

void rf_views__show(rf_views_t *views) {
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
