#include "desktop.h"

#include <string.h>

/* The launcher's menu (Config > Launcher > Menu entries) as a start menu. */

/* Entries the launcher names by the current state. */
static const char *menu__label(const bruce_launcher_tree_entry_t *entry) {
    if (strcmp(entry->label, "$WIFI_CONNECT_TEXT") == 0) {
        return wifi__is_connected() ? "Disconnect WiFi" : "Connect WiFi";
    }
    if (strcmp(entry->label, "$WIFI_AP_CONNECT_TEXT") == 0) return wifi__is_ap_running() ? "Stop AP" : "Start AP";
    if (strcmp(entry->label, "$INSTANT_BOOT_TEXT") == 0) return "Instant Boot on/off";
    if (strcmp(entry->label, "$WIFI_STARTUP_TEXT") == 0) return "WiFi on Startup on/off";
    return entry->label;
}

size_t menu__load(desktop_t *desktop, size_t depth, bruce_launcher_tree_entry_t *entries) {
    const char *path[BRUCE_LAUNCHER_TREE_MAX_DEPTH];
    for (size_t i = 0; i < depth; ++i) path[i] = desktop->path[i];
    return launcher__tree_list(path, depth, entries, BRUCE_LAUNCHER_TREE_ENTRIES_MAX);
}

static void menu__on_row(lv_event_t *event) {
    lv_obj_t *row = lv_event_get_current_target(event);
    desktop__act(lv_event_get_user_data(event), ACTION_MENU_ROW, NULL, (size_t)lv_obj_get_index(row));
}

static void menu__add_row(desktop_t *desktop, const char *icon, const char *label, bool submenu) {
    int scale = desktop->scale;
    lv_obj_t *row = desktop__box(desktop->menu);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_set_size(row, LV_PCT(100), desktop->title_height + 2 * scale);
    lv_obj_set_style_pad_hor(row, 4 * scale, 0);
    lv_obj_set_style_pad_column(row, 5 * scale, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    static const lv_state_t lit[] = {LV_STATE_FOCUSED, LV_STATE_PRESSED};
    for (size_t i = 0; i < 2; ++i) {
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, lit[i]);
        lv_obj_set_style_bg_color(row, lvgl__color(config__get_color_primary()), lit[i]);
        lv_obj_set_style_text_color(row, lvgl__color(config__get_color_background()), lit[i]);
    }
    lv_obj_add_event_cb(row, menu__on_row, LV_EVENT_CLICKED, desktop);

    int size = 14 * scale;
    if (icon[0] == '\0' || lvgl__icon_create(row, icon, size) == NULL) {
        lv_obj_set_size(desktop__box(row), size, size); /* Keeps the labels in line. */
    }
    lv_obj_t *text = lv_label_create(row);
    lv_label_set_text(text, label);
    lv_label_set_long_mode(text, LV_LABEL_LONG_DOT);
    lv_obj_set_height(text, lv_font_get_line_height(lv_obj_get_style_text_font(text, 0)));
    lv_obj_set_flex_grow(text, 1);
    if (submenu) (void)lvgl__icon_create(row, "arrow-right", 10 * scale);
}

static void menu__create(desktop_t *desktop) {
    int scale = desktop->scale;
    if (desktop->menu != NULL) lv_obj_delete(desktop->menu);
    desktop->menu = desktop__box(lv_screen_active());
    lv_obj_set_style_bg_opa(desktop->menu, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(desktop->menu, lvgl__color(config__get_color_surface()), 0);
    lv_obj_set_style_border_width(desktop->menu, scale, 0);
    lv_obj_set_style_border_color(desktop->menu, lvgl__color(config__get_color_border()), 0);
    lv_obj_set_flex_flow(desktop->menu, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(desktop->menu, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(desktop->menu, LV_DIR_VER);
}

/* Sizes it for its rows, above the taskbar, and gives it the keys. */
static void menu__show(desktop_t *desktop, int x, int width) {
    int scale = desktop->scale;
    int rows = (int)lv_obj_get_child_count(desktop->menu);
    int height = rows * (desktop->title_height + 2 * scale) + 2 * scale;
    int most = desktop->work_height - 4 * scale;
    if (height > most) height = most;
    if (width > desktop->width) width = desktop->width;
    if (x > desktop->width - width) x = desktop->width - width;
    lv_obj_set_size(desktop->menu, width, height);
    lv_obj_set_pos(desktop->menu, x, desktop->work_height - height);
    lv_obj_update_layout(desktop->menu);
    desktop->layout_dirty = true;
    desktop__set_keys(desktop, KEYS_MENU);
}

/* Rows: "Back" in a submenu, the entries, and "Leave desktop" in the main menu. */
static void menu__fill(desktop_t *desktop) {
    menu__create(desktop);
    desktop->menu_window = NULL;
    desktop->entry_count = menu__load(desktop, desktop->path_depth, desktop->entries);
    if (desktop->path_depth > 0) {
        menu__add_row(desktop, "arrow-left", desktop->path[desktop->path_depth - 1], false);
    }
    for (size_t i = 0; i < desktop->entry_count; ++i) {
        const bruce_launcher_tree_entry_t *entry = &desktop->entries[i];
        menu__add_row(desktop, entry->icon_name, menu__label(entry), entry->is_submenu);
    }
    if (desktop->path_depth == 0) menu__add_row(desktop, "power", "Leave desktop", false);
    menu__show(desktop, 0, 170 * desktop->scale);
}

/* What the title bar's buttons do, for those without a pointer. */
enum { WINDOW_ROW_MINIMISE, WINDOW_ROW_MAXIMISE, WINDOW_ROW_CLOSE };

void menu__open_window(desktop_t *desktop, window_t *window) {
    menu__create(desktop);
    desktop->menu_window = window;
    menu__add_row(
        desktop, window->minimised ? "arrow-up" : "minus", window->minimised ? "Show" : "Minimise", false
    );
    menu__add_row(
        desktop, window->maximised ? "arrow-down-bold" : "arrow-up-bold",
        window->maximised ? "Restore size" : "Maximise", false
    );
    menu__add_row(desktop, "close", "Close", false);
    lv_area_t area;
    lv_obj_get_coords(window->task, &area);
    menu__show(desktop, (int)area.x1, 110 * desktop->scale);
}

static void menu__pick_window(desktop_t *desktop, size_t row) {
    window_t *window = desktop->menu_window;
    menu__close(desktop);
    switch (row) {
        case WINDOW_ROW_MINIMISE:
            if (window->minimised) windows__focus(desktop, window);
            else windows__minimise(desktop, window);
            break;
        case WINDOW_ROW_MAXIMISE:
            windows__toggle_maximised(desktop, window);
            windows__focus(desktop, window);
            break;
        case WINDOW_ROW_CLOSE: windows__close(desktop, window); break;
        default: break;
    }
}

void menu__open(desktop_t *desktop) {
    desktop->path_depth = 0;
    menu__fill(desktop);
}

void menu__close(desktop_t *desktop) {
    if (desktop->menu == NULL) return;
    lv_obj_delete(desktop->menu);
    desktop->menu = NULL;
    desktop->menu_window = NULL;
    desktop->layout_dirty = true;
    desktop__set_keys(desktop, KEYS_APP);
}

void menu__back(desktop_t *desktop) {
    if (desktop->menu_window != NULL) { /* Opened from the taskbar: back to its button. */
        lv_obj_t *task = desktop->menu_window->task;
        menu__close(desktop);
        desktop__set_keys(desktop, KEYS_PANEL);
        lv_group_focus_obj(task);
        return;
    }
    if (desktop->path_depth == 0) {
        menu__close(desktop);
        return;
    }
    desktop->path_depth--;
    menu__fill(desktop);
}

void menu__pick(desktop_t *desktop, size_t row) {
    if (desktop->menu == NULL) return;
    if (desktop->menu_window != NULL) {
        menu__pick_window(desktop, row);
        return;
    }
    if (desktop->path_depth > 0) {
        if (row == 0) {
            menu__back(desktop);
            return;
        }
        row--;
    }
    if (row >= desktop->entry_count) {
        desktop->running = false;
        return;
    }
    const bruce_launcher_tree_entry_t *entry = &desktop->entries[row];
    if (entry->is_submenu) {
        if (desktop->path_depth == BRUCE_LAUNCHER_TREE_MAX_DEPTH) return;
        memcpy(desktop->path[desktop->path_depth++], entry->label, sizeof(entry->label));
        menu__fill(desktop);
        return;
    }
    menu__close(desktop);
    desktop__launch(desktop, menu__label(entry), entry->command);
}

static void menu__on_icon(lv_event_t *event) {
    lv_obj_t *icon = lv_event_get_current_target(event);
    desktop__act(lv_event_get_user_data(event), ACTION_ICON, NULL, (size_t)lv_obj_get_index(icon));
}

/* The apps of the main menu, also on the desktop itself. */
void menu__create_icons(desktop_t *desktop) {
    int scale = desktop->scale;
    size_t count = menu__load(desktop, 0, desktop->icon_entries);
    for (size_t i = 0; i < count; ++i) {
        const bruce_launcher_tree_entry_t *entry = &desktop->icon_entries[i];
        if (entry->is_submenu) continue;
        lv_obj_t *cell = desktop__box(desktop->icons);
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(cell, 62 * scale, 44 * scale);
        lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(cell, 3 * scale, 0);
        lv_obj_set_style_text_color(cell, lvgl__color(config__get_color_secondary()), LV_STATE_PRESSED);
        lv_obj_add_event_cb(cell, menu__on_icon, LV_EVENT_CLICKED, desktop);
        if (entry->icon_name[0] == '\0' || lvgl__icon_create(cell, entry->icon_name, 24 * scale) == NULL) {
            (void)lvgl__icon_create(cell, "application", 24 * scale);
        }
        lv_obj_t *label = lv_label_create(cell);
        lv_label_set_text(label, menu__label(entry));
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_size(label, LV_PCT(100), lv_font_get_line_height(lv_obj_get_style_text_font(label, 0)));
        desktop->icon_entries[desktop->icon_count++] = *entry; /* Only the ones shown, at the icons' index. */
    }
}
