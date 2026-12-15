#include "desktop.h"

#include <string.h>

#define CLOSE_WAIT_MS 300 /* How long an app has to end when asked, before it is ended by force. */

window_t *windows__find(desktop_t *desktop, bruce_process_id_t process_id) {
    for (size_t i = 0; i < desktop->window_count; ++i) {
        if (desktop->windows[i]->process_id == process_id) return desktop->windows[i];
    }
    return NULL;
}

bruce_display_rect_t windows__rect(const desktop_t *desktop, const window_t *window) {
    if (!window->maximised) return window->rect;
    return (bruce_display_rect_t){0, 0, (int16_t)desktop->width, (int16_t)desktop->work_height};
}

bruce_display_rect_t windows__content(const desktop_t *desktop, const window_t *window) {
    bruce_display_rect_t rect = windows__rect(desktop, window);
    int border = window->maximised ? 0 : desktop->border;
    return (bruce_display_rect_t){
        .x = (int16_t)(rect.x + border),
        .y = (int16_t)(rect.y + desktop->title_height),
        .width = (int16_t)(rect.width - 2 * border),
        .height = (int16_t)(rect.height - desktop->title_height - border),
    };
}

window_t *windows__at(const desktop_t *desktop, int x, int y) {
    for (size_t i = desktop->window_count; i-- > 0;) {
        window_t *window = desktop->windows[i];
        bruce_display_rect_t rect = windows__rect(desktop, window);
        if (!window->minimised && x >= rect.x && y >= rect.y && x < rect.x + rect.width && y < rect.y + rect.height) {
            return window;
        }
    }
    return NULL;
}

/* Puts the frame where the window is and colors it by focus. */
static void windows__update_frame(desktop_t *desktop, window_t *window) {
    bruce_display_rect_t rect = windows__rect(desktop, window);
    bool focused = window == desktop->focused;
    lv_color_t bar = lvgl__color(focused ? config__get_color_primary() : config__get_color_surface());
    lv_color_t text = lvgl__color(focused ? config__get_color_background() : config__get_color_text_muted());
    lv_obj_set_pos(window->frame, rect.x, rect.y);
    lv_obj_set_size(window->frame, rect.width, rect.height);
    lv_obj_set_width(window->title, rect.width - 3 * desktop->title_button - 6 * desktop->scale);
    lv_obj_set_pos(window->body, window->maximised ? 0 : desktop->border, desktop->title_height);
    bruce_display_rect_t content = windows__content(desktop, window);
    lv_obj_set_size(window->body, content.width, content.height);
    lv_obj_set_style_bg_color(window->frame, bar, 0);
    lv_obj_set_style_text_color(window->frame, text, 0);
    lv_obj_set_style_border_color(window->maximise, text, 0);
    /* A smaller square while maximised: the button makes the window smaller. */
    int size = (window->maximised ? 6 : 9) * desktop->scale;
    lv_obj_set_size(window->maximise, size, size);
    if (window->minimised) lv_obj_add_flag(window->frame, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(window->frame, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(window->frame);
}

static void windows__on_minimise(lv_event_t *event) {
    window_t *window = lv_event_get_user_data(event);
    desktop__act(lv_obj_get_user_data(window->frame), ACTION_MINIMISE, window, 0);
}

static void windows__on_maximise(lv_event_t *event) {
    window_t *window = lv_event_get_user_data(event);
    desktop__act(lv_obj_get_user_data(window->frame), ACTION_MAXIMISE, window, 0);
}

static void windows__on_close(lv_event_t *event) {
    window_t *window = lv_event_get_user_data(event);
    desktop__act(lv_obj_get_user_data(window->frame), ACTION_CLOSE, window, 0);
}

/* The `place`th button from the right. */
static lv_obj_t *windows__title_button(desktop_t *desktop, window_t *window, int place, lv_event_cb_t clicked) {
    lv_obj_t *button = desktop__box(window->frame);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(button, desktop->title_button, desktop->title_height);
    lv_obj_align(button, LV_ALIGN_TOP_RIGHT, -place * desktop->title_button, 0);
    lv_obj_set_style_bg_color(button, lvgl__color(config__get_color_secondary()), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_add_event_cb(button, clicked, LV_EVENT_CLICKED, window);
    return button;
}

static void windows__create_frame(desktop_t *desktop, window_t *window) {
    window->frame = desktop__box(desktop->frames);
    lv_obj_set_user_data(window->frame, desktop);
    lv_obj_set_style_bg_opa(window->frame, LV_OPA_COVER, 0);

    window->body = desktop__box(window->frame);
    lv_obj_set_style_bg_opa(window->body, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(window->body, lvgl__color(config__get_color_background()), 0);

    window->title = lv_label_create(window->frame);
    lv_label_set_text(window->title, window->name);
    lv_label_set_long_mode(window->title, LV_LABEL_LONG_DOT);
    int line = lv_font_get_line_height(lv_obj_get_style_text_font(window->title, 0));
    lv_obj_set_height(window->title, line);
    lv_obj_set_pos(window->title, 4 * desktop->scale, (desktop->title_height - line) / 2);

    int icon = 12 * desktop->scale;
    lv_obj_t *close = windows__title_button(desktop, window, 0, windows__on_close);
    lv_obj_t *sign = lvgl__icon_create(close, "close", icon);
    if (sign != NULL) lv_obj_center(sign);
    lv_obj_t *maximise = windows__title_button(desktop, window, 1, windows__on_maximise);
    window->maximise = desktop__box(maximise);
    lv_obj_set_style_border_width(window->maximise, desktop->scale, 0);
    lv_obj_center(window->maximise);
    lv_obj_t *minimise = windows__title_button(desktop, window, 2, windows__on_minimise);
    sign = lvgl__icon_create(minimise, "minus", icon);
    if (sign != NULL) lv_obj_center(sign);
}

static size_t windows__shown(const desktop_t *desktop) {
    size_t count = 0;
    for (size_t i = 0; i < desktop->window_count; ++i) count += !desktop->windows[i]->minimised;
    return count;
}

static window_t *windows__lowest(const desktop_t *desktop, const window_t *except) {
    for (size_t i = 0; i < desktop->window_count; ++i) {
        if (!desktop->windows[i]->minimised && desktop->windows[i] != except) return desktop->windows[i];
    }
    return NULL;
}

bool windows__add(desktop_t *desktop, const bruce_process_snapshot_t *process, bool minimised) {
    if (desktop->window_count == DESKTOP_MAX_WINDOWS) return false;
    window_t *window = memory__calloc(1, sizeof(*window));
    if (window == NULL) return false;
    window->process_id = process->id;
    window->alive = true;
    apps__describe(desktop, process->name, window);

    /* Each new window a title bar further down, starting over after four. */
    int step = (int)(desktop->window_count % 4) * desktop->title_height;
    window->rect = (bruce_display_rect_t){
        .x = (int16_t)(desktop->width / 16 + step),
        .y = (int16_t)(step / 2),
        .width = (int16_t)(desktop->width * 3 / 4),
        .height = (int16_t)(desktop->work_height * 4 / 5),
    };
    window->maximised = desktop->work_height < 160 * desktop->scale; /* Too small to share. */
    window->minimised = true;
    desktop->windows[desktop->window_count++] = window;
    windows__create_frame(desktop, window);
    panel__add_task(desktop, window);
    if (minimised) windows__update_frame(desktop, window);
    else windows__focus(desktop, window);
    panel__update(desktop);
    return true;
}

void windows__remove(desktop_t *desktop, window_t *window) {
    if (desktop->menu_window == window) menu__close(desktop);
    size_t kept = 0;
    for (size_t i = 0; i < desktop->window_count; ++i) {
        if (desktop->windows[i] != window) desktop->windows[kept++] = desktop->windows[i];
    }
    desktop->window_count = kept;
    lv_obj_delete(window->frame);
    lv_obj_delete(window->task);
    if (desktop->action_window == window) desktop->action = ACTION_NONE;
    bool focused = desktop->focused == window;
    if (focused) desktop->focused = NULL;
    memory__free(window);
    if (focused) {
        window_t *next = NULL;
        for (size_t i = 0; i < desktop->window_count; ++i) {
            if (!desktop->windows[i]->minimised) next = desktop->windows[i];
        }
        windows__focus(desktop, next);
    }
    desktop->layout_dirty = true;
    panel__update(desktop);
}

void windows__focus(desktop_t *desktop, window_t *window) {
    window_t *before = desktop->focused;
    desktop->focused = window;
    if (before != NULL && before != window) windows__update_frame(desktop, before);
    if (window != NULL) {
        if (window->minimised && windows__shown(desktop) == BRUCE_DISPLAY_MAX_WINDOWS) {
            windows__minimise(desktop, windows__lowest(desktop, window));
            desktop->focused = window;
        }
        bool changed = window->minimised || desktop->windows[desktop->window_count - 1] != window;
        window->minimised = false;
        size_t kept = 0;
        for (size_t i = 0; i < desktop->window_count; ++i) {
            if (desktop->windows[i] != window) desktop->windows[kept++] = desktop->windows[i];
        }
        desktop->windows[kept] = window;
        if (changed) {
            lv_obj_move_foreground(window->frame);
            desktop->layout_dirty = true;
        }
        windows__update_frame(desktop, window);
    }
    panel__update(desktop);
}

void windows__minimise(desktop_t *desktop, window_t *window) {
    window->minimised = true;
    desktop->layout_dirty = true;
    windows__update_frame(desktop, window);
    if (desktop->focused != window) {
        panel__update(desktop);
        return;
    }
    window_t *next = NULL;
    for (size_t i = 0; i < desktop->window_count; ++i) {
        if (!desktop->windows[i]->minimised) next = desktop->windows[i];
    }
    windows__focus(desktop, next);
}

void windows__toggle_maximised(desktop_t *desktop, window_t *window) {
    window->maximised = !window->maximised;
    desktop->layout_dirty = true;
    windows__update_frame(desktop, window);
}

void windows__set_rect(desktop_t *desktop, window_t *window, bruce_display_rect_t rect) {
    int scale = desktop->scale;
    if (rect.width < 100 * scale) rect.width = (int16_t)(100 * scale);
    if (rect.height < 70 * scale) rect.height = (int16_t)(70 * scale);
    if (rect.width > desktop->width) rect.width = (int16_t)desktop->width;
    if (rect.height > desktop->work_height) rect.height = (int16_t)desktop->work_height;
    /* Some of the title bar always stays in reach. */
    int reach = 40 * scale;
    if (rect.x < reach - rect.width) rect.x = (int16_t)(reach - rect.width);
    if (rect.x > desktop->width - reach) rect.x = (int16_t)(desktop->width - reach);
    if (rect.y < 0) rect.y = 0;
    if (rect.y > desktop->work_height - desktop->title_height) {
        rect.y = (int16_t)(desktop->work_height - desktop->title_height);
    }
    if (memcmp(&rect, &window->rect, sizeof(rect)) == 0) return;
    window->rect = rect;
    desktop->layout_dirty = true;
    windows__update_frame(desktop, window);
}

/* Asks the app to end, and ends it by force if it goes on (many go back to a
 * menu instead), so one click closes it and the window goes at once. */
void windows__close(desktop_t *desktop, window_t *window) {
    bruce_process_id_t id = window->process_id;
    bruce_process_snapshot_t process;
    if (process__terminate(id) == BRUCE_OK) {
        uint64_t until = runtime__now() + CLOSE_WAIT_MS;
        while (process__snapshot(id, &process) == BRUCE_OK && runtime__now() < until) {
            if (runtime__delay(10) != BRUCE_OK) break;
        }
    }
    if (process__snapshot(id, &process) == BRUCE_OK) (void)process__kill(id);
    windows__remove(desktop, window);
    desktop->refresh = true;
}

bruce_display_tile_t windows__own(const lv_obj_t *obj) {
    lv_area_t area;
    lv_obj_get_coords(obj, &area);
    return (bruce_display_tile_t){
        BRUCE_PROCESS_ID_INVALID,
        {(int16_t)area.x1, (int16_t)area.y1, (int16_t)lv_area_get_width(&area), (int16_t)lv_area_get_height(&area)},
    };
}

/* Hands the windows to Core, which shows the apps in them: each window's frame,
 * then its app, and above all windows the taskbar and the menu. */
void windows__apply(desktop_t *desktop) {
    lv_obj_update_layout(desktop->panel);
    for (;;) {
        bruce_display_tile_t tiles[2 * BRUCE_DISPLAY_MAX_WINDOWS + 2];
        size_t count = 0;
        for (size_t i = 0; i < desktop->window_count; ++i) {
            const window_t *window = desktop->windows[i];
            if (window->minimised) continue;
            tiles[count++] =
                (bruce_display_tile_t){BRUCE_PROCESS_ID_INVALID, windows__rect(desktop, window)};
            if (!window->alive) continue;
            tiles[count++] = (bruce_display_tile_t){window->process_id, windows__content(desktop, window)};
        }
        /* Even without windows: an app started now waits for one. */
        tiles[count++] = windows__own(desktop->panel);
        if (desktop->menu != NULL) tiles[count++] = windows__own(desktop->menu);
        bruce_result_t result = display__set_tiles(tiles, count);
        if (result == BRUCE_OK) {
            desktop->layout_dirty = false;
            return;
        }
        if (result == BRUCE_ERR_UNSUPPORTED) {
            (void)notification__push("Desktop needs: config display buffered on, and a restart", 5000);
            desktop->running = false;
            return;
        }
        window_t *lowest = windows__lowest(desktop, NULL);
        if (result != BRUCE_ERR_NO_MEMORY || lowest == NULL) return; /* E.g. an app just ended: again soon. */
        (void)notification__push("Desktop: not enough memory for all windows", 3000);
        windows__minimise(desktop, lowest);
    }
}
