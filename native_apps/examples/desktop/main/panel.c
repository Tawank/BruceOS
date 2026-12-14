#include "desktop.h"

#include <stdio.h>
#include <string.h>

#define PANEL_ICON 14
#define PANEL_MIN_LABEL 24 /* With less room a button has only its icon. */

static void panel__on_start(lv_event_t *event) { desktop__act(lv_event_get_user_data(event), ACTION_START, NULL, 0); }

static void panel__on_task(lv_event_t *event) {
    window_t *window = lv_event_get_user_data(event);
    desktop__act(lv_obj_get_user_data(window->frame), ACTION_TASK, window, 0);
}

static void panel__on_task_held(lv_event_t *event) {
    window_t *window = lv_event_get_user_data(event);
    desktop__act(lv_obj_get_user_data(window->frame), ACTION_TASK_MENU, window, 0);
}

static void panel__focus_style(const desktop_t *desktop, lv_obj_t *button) {
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_outline_width(button, 2 * desktop->scale, LV_STATE_FOCUSED);
    lv_obj_set_style_outline_pad(button, -2 * desktop->scale, LV_STATE_FOCUSED);
    lv_obj_set_style_outline_color(button, lvgl__color(config__get_color_secondary()), LV_STATE_FOCUSED);
    lv_obj_set_style_bg_color(button, lvgl__color(config__get_color_secondary()), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_STATE_PRESSED);
}

void panel__create(desktop_t *desktop) {
    int scale = desktop->scale;
    int height = desktop->height - desktop->work_height;
    desktop->panel = desktop__box(lv_screen_active());
    lv_obj_set_pos(desktop->panel, 0, desktop->work_height);
    lv_obj_set_size(desktop->panel, desktop->width, height);
    lv_obj_set_style_bg_opa(desktop->panel, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(desktop->panel, lvgl__color(config__get_color_surface()), 0);
    lv_obj_set_style_border_width(desktop->panel, scale, 0);
    lv_obj_set_style_border_side(desktop->panel, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_color(desktop->panel, lvgl__color(config__get_color_border()), 0);
    lv_obj_set_flex_flow(desktop->panel, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(
        desktop->panel, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER
    );

    desktop->start = desktop__box(desktop->panel);
    lv_obj_set_size(desktop->start, height + 6 * scale, LV_PCT(100));
    lv_obj_set_style_text_color(desktop->start, lvgl__color(config__get_color_primary()), 0);
    panel__focus_style(desktop, desktop->start);
    lv_obj_add_event_cb(desktop->start, panel__on_start, LV_EVENT_CLICKED, desktop);
    lv_obj_t *icon = lvgl__icon_create(desktop->start, "apps", height - 8 * scale);
    if (icon != NULL) lv_obj_center(icon);

    desktop->tasks = desktop__box(desktop->panel);
    lv_obj_set_height(desktop->tasks, LV_PCT(100));
    lv_obj_set_flex_grow(desktop->tasks, 1);
    lv_obj_set_flex_flow(desktop->tasks, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(desktop->tasks, 2 * scale, 0);

    tray__create(desktop);

    desktop->clock = lv_label_create(desktop->panel);
    lv_obj_set_style_pad_hor(desktop->clock, 4 * scale, 0);
    lv_label_set_text(desktop->clock, "--:--");
    panel__update_clock(desktop);
    tray__update(desktop);
}

void panel__add_task(desktop_t *desktop, window_t *window) {
    window->task = desktop__box(desktop->tasks);
    lv_obj_set_height(window->task, LV_PCT(100));
    lv_obj_set_flex_grow(window->task, 1);
    lv_obj_set_style_max_width(window->task, 90 * desktop->scale, 0);
    lv_obj_set_style_pad_hor(window->task, 3 * desktop->scale, 0);
    lv_obj_set_style_border_width(window->task, 2 * desktop->scale, 0);
    panel__focus_style(desktop, window->task);
    lv_obj_add_event_cb(window->task, panel__on_task, LV_EVENT_SHORT_CLICKED, window);
    lv_obj_add_event_cb(window->task, panel__on_task_held, LV_EVENT_LONG_PRESSED, window);
    lv_obj_set_flex_flow(window->task, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(window->task, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(window->task, 3 * desktop->scale, 0);
    int icon = PANEL_ICON * desktop->scale;
    if (lvgl__icon_create(window->task, window->icon, icon) == NULL) {
        (void)lvgl__icon_create(window->task, "application", icon);
    }
    window->task_label = lv_label_create(window->task);
    lv_label_set_text(window->task_label, window->name);
    lv_label_set_long_mode(window->task_label, LV_LABEL_LONG_DOT);
    int line = lv_font_get_line_height(lv_obj_get_style_text_font(window->task_label, 0));
    lv_obj_set_height(window->task_label, line);
    lv_obj_set_flex_grow(window->task_label, 1);
    if (desktop->keys == KEYS_PANEL) lv_group_add_obj(desktop->group, window->task);
}

/* Open windows have a line on top, in the primary color for the focused one. */
void panel__update(desktop_t *desktop) {
    int scale = desktop->scale;
    lv_obj_update_layout(desktop->panel);
    int room = desktop->width - lv_obj_get_width(desktop->start) - lv_obj_get_width(desktop->tray) -
               lv_obj_get_width(desktop->clock);
    if (desktop->window_count > 0) room = room / (int)desktop->window_count - 2 * scale;
    bool labels = room >= (PANEL_ICON + 9 + PANEL_MIN_LABEL) * scale;
    for (size_t i = 0; i < desktop->window_count; ++i) {
        const window_t *window = desktop->windows[i];
        if (labels) lv_obj_remove_flag(window->task_label, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(window->task_label, LV_OBJ_FLAG_HIDDEN);
        bool focused = window == desktop->focused;
        uint16_t line = focused ? config__get_color_primary() : config__get_color_border();
        uint16_t text = window->minimised ? config__get_color_text_muted() : config__get_color_text();
        lv_obj_set_style_border_side(
            window->task, window->minimised ? LV_BORDER_SIDE_NONE : LV_BORDER_SIDE_TOP, 0
        );
        lv_obj_set_style_border_color(window->task, lvgl__color(line), 0);
        lv_obj_set_style_text_color(window->task, lvgl__color(text), 0);
    }
}

void panel__update_clock(desktop_t *desktop) {
    bruce_clock_datetime_t now;
    if (clock__get_local(&now) != BRUCE_OK) return;
    char text[12];
    snprintf(text, sizeof(text), "%02u:%02u", (unsigned)now.hour, (unsigned)now.minute);
    if (strcmp(text, lv_label_get_text(desktop->clock)) != 0) lv_label_set_text(desktop->clock, text);
}
