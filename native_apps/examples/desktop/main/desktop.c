/* A desktop in the style of KDE: running apps in windows, a taskbar and a
 * start menu. Core shows the apps and passes them the input, as in the process
 * preview: display__set_tiles() and input__forward(). */
#include "desktop.h"

#include <stdio.h>
#include <string.h>

#define POLL_MS 500
#define INPUT_MS 100
#define HOLD_MS 600       /* Holding Back this long takes the keys from the app to the taskbar. */
#define MENU_HOLD_MS 1000 /* Holding Select on an app in the taskbar opens its menu. */
#define DOUBLE_TAP_MS 400 /* On a title bar: maximises. */
#define RESIZE_MS 150     /* The app draws anew on each size, so not on every movement. */
#define NEW_APP_MS 3000

typedef enum { TOUCH_NONE, TOUCH_LVGL, TOUCH_APP, TOUCH_MOVE, TOUCH_RESIZE } touch_target_t;

static struct {
    touch_target_t target;
    bruce_process_id_t process_id; /* Of the window touched; the window may be gone before the finger. */
    int x, y;                      /* Where it started. */
    int last_x, last_y;
    bool moved;
    bruce_display_rect_t rect; /* The window's then. */
    uint64_t resized_ms;
    bruce_process_id_t tapped; /* The last tap on a title bar. */
    uint64_t tapped_ms;
} s_touch;

/* Every process and when it was first seen. */
static struct {
    bruce_process_id_t id;
    uint64_t since_ms;
} s_seen[BRUCE_PROCESS_MAX];
static size_t s_seen_count;

lv_obj_t *desktop__box(lv_obj_t *parent) {
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE);
    return box;
}

void desktop__act(desktop_t *desktop, action_t action, window_t *window, size_t index) {
    desktop->action = action;
    desktop->action_window = window;
    desktop->action_index = index;
}

void desktop__set_keys(desktop_t *desktop, keys_t keys) {
    desktop->keys = keys;
    lv_group_remove_all_objs(desktop->group);
    if (keys == KEYS_PANEL) {
        lv_group_add_obj(desktop->group, desktop->start);
        uint32_t count = lv_obj_get_child_count(desktop->tasks);
        for (uint32_t i = 0; i < count; ++i) lv_group_add_obj(desktop->group, lv_obj_get_child(desktop->tasks, (int32_t)i));
    } else if (keys == KEYS_MENU) {
        uint32_t count = lv_obj_get_child_count(desktop->menu);
        for (uint32_t i = 0; i < count; ++i) lv_group_add_obj(desktop->group, lv_obj_get_child(desktop->menu, (int32_t)i));
    }
}

/* Does the command line set `name` itself, as in "BG=1 wifi toggle"? */
static bool desktop__command_sets(const char *command, const char *name) {
    size_t length = strlen(name);
    while (*command != '\0') {
        while (*command == ' ') command++;
        const char *end = command + strcspn(command, " ");
        const char *equals = memchr(command, '=', (size_t)(end - command));
        if (equals == NULL) return false;
        if ((size_t)(equals - command) == length && strncmp(command, name, length) == 0) return true;
        command = end;
    }
    return false;
}

void desktop__launch(desktop_t *desktop, const char *label, const char *command) {
    char line[DESKTOP_COMMAND_MAX];
    snprintf(line, sizeof(line), "%s%s", desktop__command_sets(command, "GUI") ? "" : "GUI=1 ", command);
    if (strchr(command, '/') != NULL) {
        /* Core may ask about a file's permissions, on this screen: out of the way, windows. */
        bruce_display_tile_t panel = windows__own(desktop->panel);
        (void)display__set_tiles(&panel, 1);
        desktop->layout_dirty = true;
    }
    /* In front, as the launcher starts it: Core holds the app until it has a
     * window. Entries with BG=1 of their own have no screen. */
    int result = app_runner__run_command(line, BRUCE_LAUNCH_FOREGROUND);
    desktop->refresh = true;
    if (desktop->layout_dirty) lv_obj_invalidate(lv_screen_active());
    if (result < 0) {
        char message[96];
        snprintf(message, sizeof(message), "%s: %s", label, result__to_string(result));
        (void)notification__push(message, 3000);
        return;
    }
    /* An app that runs only once may be running: show that one. Core has put it in front. */
    window_t *window = windows__find(desktop, (bruce_process_id_t)result);
    if (window == NULL) return;
    (void)process__to_foreground();
    desktop->layout_dirty = true; /* That ended the windows. */
    windows__focus(desktop, window);
}

static uint64_t desktop__seen_since(bruce_process_id_t id) {
    for (size_t i = 0; i < s_seen_count; ++i) {
        if (s_seen[i].id == id) return s_seen[i].since_ms;
    }
    return 0;
}

static size_t desktop__list(bruce_process_snapshot_t *processes) {
    size_t count = 0;
    if (process__list(processes, BRUCE_PROCESS_MAX, &count) != BRUCE_OK) return 0;
    return count < BRUCE_PROCESS_MAX ? count : BRUCE_PROCESS_MAX;
}

static void desktop__remember(const bruce_process_snapshot_t *processes, size_t count) {
    uint64_t now = runtime__now();
    uint64_t since[BRUCE_PROCESS_MAX];
    for (size_t i = 0; i < count; ++i) {
        since[i] = desktop__seen_since(processes[i].id);
        if (since[i] == 0) since[i] = now;
    }
    for (size_t i = 0; i < count; ++i) {
        s_seen[i].id = processes[i].id;
        s_seen[i].since_ms = since[i];
    }
    s_seen_count = count;
}

/* A window for every app with a screen, as the process preview shows them. */
static void desktop__refresh(desktop_t *desktop, bruce_process_snapshot_t *processes) {
    size_t count = desktop__list(processes);
    if (count == 0) return;
    for (size_t w = desktop->window_count; w-- > 0;) {
        window_t *window = desktop->windows[w];
        const bruce_process_snapshot_t *process = NULL;
        for (size_t i = 0; i < count && process == NULL; ++i) {
            if (processes[i].id == window->process_id) process = &processes[i];
        }
        bool alive = process != NULL && process->state == BRUCE_PROCESS_BACKGROUND;
        if (alive != window->alive) {
            window->alive = alive;
            desktop->layout_dirty = true;
        }
        if (process == NULL) {
            windows__remove(desktop, window);
            w = desktop->window_count; /* Their order may have changed. */
        }
    }
    bruce_process_id_t self = process__current_id();
    for (size_t i = 0; i < count; ++i) {
        const bruce_process_snapshot_t *process = &processes[i];
        if (process->id == self || !process->gui_requested || !process->presentable || process->blocked_on_wait ||
            process->state != BRUCE_PROCESS_BACKGROUND || windows__find(desktop, process->id) != NULL) {
            continue;
        }
        /* The launcher is behind the desktop already; it stays in the taskbar. */
        bool minimised = !desktop->shown_before && strcmp(process->name, "bruce_launcher") == 0;
        (void)windows__add(desktop, process, minimised);
    }
    desktop->shown_before = true;
    desktop__remember(processes, count);
}

/* Another app came to the front. One that has just started, say from an app in
 * a window, goes into a window of its own; another the user switched to. */
static bool desktop__take_back(bruce_process_snapshot_t *processes) {
    size_t count = desktop__list(processes);
    uint64_t now = runtime__now();
    for (size_t i = 0; i < count; ++i) {
        if (processes[i].state != BRUCE_PROCESS_FOREGROUND) continue;
        uint64_t since = desktop__seen_since(processes[i].id);
        return (since == 0 || now - since < NEW_APP_MS) && process__to_foreground() == BRUCE_OK;
    }
    return false;
}

static void desktop__run_action(desktop_t *desktop) {
    action_t action = desktop->action;
    window_t *window = desktop->action_window;
    desktop->action = ACTION_NONE;
    switch (action) {
        case ACTION_MINIMISE: windows__minimise(desktop, window); break;
        case ACTION_MAXIMISE: windows__toggle_maximised(desktop, window); break;
        case ACTION_CLOSE: windows__close(desktop, window); break;
        case ACTION_TASK_MENU: menu__open_window(desktop, window); break;
        case ACTION_TASK:
            menu__close(desktop);
            if (window == desktop->focused) windows__minimise(desktop, window);
            else windows__focus(desktop, window);
            if (desktop->keys == KEYS_PANEL) desktop__set_keys(desktop, KEYS_APP);
            break;
        case ACTION_START:
            if (desktop->menu != NULL && desktop->menu_window == NULL) menu__close(desktop);
            else menu__open(desktop);
            break;
        case ACTION_MENU_ROW: menu__pick(desktop, desktop->action_index); break;
        case ACTION_ICON: {
            const bruce_launcher_tree_entry_t *entry = &desktop->icon_entries[desktop->action_index];
            desktop__launch(desktop, entry->label, entry->command);
            break;
        }
        default: break;
    }
}

static void desktop__touch_press(desktop_t *desktop, const bruce_input_event_t *event) {
    s_touch.target = TOUCH_LVGL;
    s_touch.x = s_touch.last_x = event->x;
    s_touch.y = s_touch.last_y = event->y;
    s_touch.moved = false;
    if (desktop->keys == KEYS_PANEL) desktop__set_keys(desktop, KEYS_APP);
    if (event->y >= desktop->work_height) return; /* The taskbar. */
    if (desktop->menu != NULL) {
        lv_area_t area;
        lv_obj_get_coords(desktop->menu, &area);
        if (event->x >= area.x1 && event->x <= area.x2 && event->y >= area.y1 && event->y <= area.y2) return;
        menu__close(desktop);
        s_touch.target = TOUCH_NONE;
        return;
    }
    window_t *window = windows__at(desktop, event->x, event->y);
    if (window == NULL) return; /* The desktop's icons. */
    if (window != desktop->focused) windows__focus(desktop, window);

    bruce_display_rect_t rect = windows__rect(desktop, window);
    s_touch.process_id = window->process_id;
    s_touch.rect = rect;
    if (event->y < rect.y + desktop->title_height) {
        if (event->x < rect.x + rect.width - 3 * desktop->title_button) s_touch.target = TOUCH_MOVE;
    } else if (!window->maximised && event->x >= rect.x + rect.width - desktop->grip &&
               event->y >= rect.y + rect.height - desktop->grip) {
        s_touch.target = TOUCH_RESIZE;
    } else {
        s_touch.target = TOUCH_APP;
    }
}

static void desktop__drag(desktop_t *desktop, window_t *window, bool released) {
    int dx = s_touch.last_x - s_touch.x, dy = s_touch.last_y - s_touch.y;
    int slack = 4 * desktop->scale;
    if (!s_touch.moved) {
        if (dx > -slack && dx < slack && dy > -slack && dy < slack) return;
        s_touch.moved = true;
        if (window->maximised) { /* Pulled off the top, it gets its size back under the finger. */
            s_touch.rect = window->rect;
            s_touch.rect.x = (int16_t)(s_touch.x - window->rect.width / 2);
            s_touch.rect.y = 0;
            windows__toggle_maximised(desktop, window);
        }
    }
    if (desktop->epaper && !released) return;
    bruce_display_rect_t rect = s_touch.rect;
    if (s_touch.target == TOUCH_MOVE) {
        rect.x = (int16_t)(rect.x + dx);
        rect.y = (int16_t)(rect.y + dy);
    } else {
        uint64_t now = runtime__now();
        if (!released && now - s_touch.resized_ms < RESIZE_MS) return;
        s_touch.resized_ms = now;
        rect.width = (int16_t)(rect.width + dx);
        rect.height = (int16_t)(rect.height + dy);
    }
    windows__set_rect(desktop, window, rect);
}

static void desktop__on_touch(desktop_t *desktop, const bruce_input_event_t *event) {
    if (event->action == BRUCE_INPUT_PRESS) desktop__touch_press(desktop, event);
    bool released = event->action == BRUCE_INPUT_RELEASE;
    s_touch.last_x = event->x;
    s_touch.last_y = event->y;
    window_t *window = windows__find(desktop, s_touch.process_id);
    switch (s_touch.target) {
        case TOUCH_LVGL: lvgl__input(event); break;
        case TOUCH_APP:
            if (window != NULL) (void)input__forward(window->process_id, event);
            break;
        case TOUCH_MOVE:
        case TOUCH_RESIZE:
            if (window == NULL) break;
            desktop__drag(desktop, window, released);
            if (!released || s_touch.moved || s_touch.target != TOUCH_MOVE) break;
            if (s_touch.tapped == window->process_id && runtime__now() - s_touch.tapped_ms < DOUBLE_TAP_MS) {
                windows__toggle_maximised(desktop, window);
                s_touch.tapped = BRUCE_PROCESS_ID_INVALID;
            } else {
                s_touch.tapped = window->process_id;
                s_touch.tapped_ms = runtime__now();
            }
            break;
        default: break;
    }
    if (released) s_touch.target = TOUCH_NONE;
}

static bool desktop__is_back(const bruce_input_event_t *event) {
    /* '`' typed on a keyboard has Back's code, but is a character. */
    bool typed = event->type == BRUCE_INPUT_KEY && event->value == event->code;
    return !typed && (event->code == BRUCE_INPUT_CODE_BACK || event->code == BRUCE_INPUT_CODE_BUTTON_B);
}

/* Keys in the taskbar and the menu: any direction moves, Select picks, Back leaves. */
static void desktop__navigate(desktop_t *desktop, bruce_input_event_t event) {
    if (event.action != BRUCE_INPUT_PRESS) return;
    if (desktop__is_back(&event)) {
        if (desktop->keys == KEYS_MENU) menu__back(desktop);
        else desktop__set_keys(desktop, KEYS_APP);
        return;
    }
    bool select = event.code == BRUCE_INPUT_CODE_SELECT || event.code == BRUCE_INPUT_CODE_BUTTON_A;
    if (select && desktop->keys == KEYS_PANEL) {
        const lv_obj_t *button = lv_group_get_focused(desktop->group);
        for (size_t i = 0; i < desktop->window_count; ++i) {
            window_t *window = desktop->windows[i];
            if (window->task != button) continue;
            if (input__wait_long_press(&event, MENU_HOLD_MS)) {
                menu__open_window(desktop, window);
                return;
            }
            break;
        }
    }
    switch (event.code) {
        case BRUCE_INPUT_CODE_UP:
        case BRUCE_INPUT_CODE_LEFT: event.code = BRUCE_INPUT_CODE_PREV; break;
        case BRUCE_INPUT_CODE_DOWN:
        case BRUCE_INPUT_CODE_RIGHT: event.code = BRUCE_INPUT_CODE_NEXT; break;
        case BRUCE_INPUT_CODE_BUTTON_A: event.code = BRUCE_INPUT_CODE_SELECT; break;
        default: break;
    }
    lvgl__input(&event);
}

static void desktop__on_key(desktop_t *desktop, const bruce_input_event_t *event) {
    if (desktop->keys != KEYS_APP) {
        desktop__navigate(desktop, *event);
        return;
    }
    if (desktop->focused == NULL) {
        if (event->action == BRUCE_INPUT_PRESS) desktop__set_keys(desktop, KEYS_PANEL);
        return;
    }
    bruce_process_id_t app = desktop->focused->process_id;
    if (event->action != BRUCE_INPUT_PRESS || !desktop__is_back(event)) {
        (void)input__forward(app, event);
        return;
    }
    /* Back goes to the app once it is clear that it isn't held. */
    if (input__wait_long_press(event, HOLD_MS)) {
        desktop__set_keys(desktop, KEYS_PANEL);
        return;
    }
    bruce_input_event_t release = *event;
    release.action = BRUCE_INPUT_RELEASE;
    release.timestamp_ms = runtime__now();
    (void)input__forward(app, event);
    (void)input__forward(app, &release);
}

static void desktop__build(desktop_t *desktop) {
    int scale = desktop->scale = display__ui_scale();
    desktop->width = display__screen_width();
    desktop->height = display__screen_height();
    desktop->epaper = display__is_epaper();
    bool touch = input__has_touchscreen(); /* Finger-sized; a mouse points precisely. */
    desktop->work_height = desktop->height - (touch ? 26 : 20) * scale;
    desktop->title_height = (touch ? 20 : 15) * scale;
    desktop->title_button = (touch ? 22 : 16) * scale;
    desktop->border = scale;
    desktop->grip = 10 * scale;
    desktop->group = lv_group_get_default();
    lv_group_set_default(NULL); /* desktop__set_keys() fills it. */

    lv_obj_t *screen = lv_screen_active();
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    if (!desktop->epaper) {
        lv_color_t background = lvgl__color(config__get_color_background());
        lv_obj_set_style_bg_grad_dir(screen, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_bg_grad_color(
            screen, lv_color_mix(lvgl__color(config__get_color_primary()), background, 80), 0
        );
    }
    desktop->icons = desktop__box(screen);
    lv_obj_set_size(desktop->icons, desktop->width, desktop->work_height);
    lv_obj_set_style_pad_all(desktop->icons, 4 * scale, 0);
    lv_obj_set_style_pad_gap(desktop->icons, 4 * scale, 0);
    lv_obj_set_flex_flow(desktop->icons, LV_FLEX_FLOW_COLUMN_WRAP);
    menu__create_icons(desktop);
    apps__load_icons(desktop);
    desktop->frames = desktop__box(screen);
    lv_obj_set_size(desktop->frames, desktop->width, desktop->height);
    panel__create(desktop);
}

static void desktop__run(desktop_t *desktop, bruce_process_snapshot_t *processes) {
    uint64_t refresh_at = 0;
    bool away = false;
    desktop->running = true;
    while (desktop->running) {
        uint64_t now = runtime__now();
        if (!away && (desktop->refresh || now >= refresh_at)) {
            /* An app told to close takes a moment; look again soon. */
            refresh_at = now + (desktop->refresh ? INPUT_MS : POLL_MS);
            desktop->refresh = false;
            desktop__refresh(desktop, processes);
            panel__update_clock(desktop);
            tray__update(desktop);
        }
        if (!away && desktop->layout_dirty) windows__apply(desktop);
        uint32_t wait = lvgl__step();
        if (desktop->action != ACTION_NONE) {
            desktop__run_action(desktop);
            continue;
        }
        if (wait > INPUT_MS) wait = INPUT_MS;

        bruce_input_event_t event;
        bruce_result_t result = input__read(&event, wait);
        if (result == BRUCE_ERR_NOT_FOREGROUND) {
            s_touch.target = TOUCH_NONE;
            /* Asked once: an app started later, from the one now in front, is none of the desktop's. */
            if (!away && desktop__take_back(processes)) {
                refresh_at = 0;
            } else if (process__snapshot(process__current_id(), &processes[0]) == BRUCE_OK &&
                       processes[0].state == BRUCE_PROCESS_FOREGROUND) {
                away = false;
                refresh_at = 0;
            } else {
                away = true;
            }
            if (runtime__delay(away ? INPUT_MS : 1) != BRUCE_OK) return;
            /* Core ended the windows when the other app came to the front. */
            desktop->layout_dirty = true;
            continue;
        }
        if (result != BRUCE_OK && result != BRUCE_ERR_TIMEOUT) return;
        if (away) {
            away = false;
            desktop->layout_dirty = true;
            refresh_at = 0;
        }
        /* Everything waiting at once, so a drag skips to where the finger is. */
        for (int i = 0; result == BRUCE_OK && i < 16; ++i) {
            if (event.type == BRUCE_INPUT_TOUCH) desktop__on_touch(desktop, &event);
            else desktop__on_key(desktop, &event);
            if (desktop->action != ACTION_NONE) break;
            result = input__read(&event, 0);
        }
    }
}

int app_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    desktop_t *desktop = memory__calloc(1, sizeof(*desktop));
    bruce_process_snapshot_t *processes = memory__calloc(BRUCE_PROCESS_MAX, sizeof(*processes));
    bruce_result_t result = BRUCE_ERR_NO_MEMORY;
    if (desktop != NULL && processes != NULL) {
        desktop->entries = memory__calloc(BRUCE_LAUNCHER_TREE_ENTRIES_MAX, sizeof(*desktop->entries));
        desktop->icon_entries = memory__calloc(BRUCE_LAUNCHER_TREE_ENTRIES_MAX, sizeof(*desktop->icon_entries));
        if (desktop->entries != NULL && desktop->icon_entries != NULL) result = lvgl__begin();
    }
    if (result == BRUCE_OK) {
        desktop__build(desktop);
        desktop__run(desktop, processes);
        (void)display__set_tiles(NULL, 0);
        lvgl__end();
        for (size_t i = 0; i < desktop->window_count; ++i) memory__free(desktop->windows[i]);
    }
    if (desktop != NULL) {
        memory__free(desktop->entries);
        memory__free(desktop->icon_entries);
    }
    memory__free(processes);
    memory__free(desktop);
    return result;
}
