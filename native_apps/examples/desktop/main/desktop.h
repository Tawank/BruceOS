#pragma once

#include "bruce_sdk.h"
#include "core_sdk/config.h"
#include "core_sdk/launcher.h"
#include "core_sdk/lvgl.h"

#define DESKTOP_MAX_WINDOWS 16 /* Minimised ones included; BRUCE_DISPLAY_MAX_WINDOWS show at once. */
#define DESKTOP_COMMAND_MAX (BRUCE_LAUNCHER_ENTRY_COMMAND_MAX + 16)

#define DESKTOP_MAX_PROGRAMS 48
#define DESKTOP_PROGRAM_MAX 32

/* A command in the launcher's menu and its icon. */
typedef struct {
    char program[DESKTOP_PROGRAM_MAX];
    char icon[BRUCE_LAUNCHER_ENTRY_ICON_MAX];
    bool own; /* The entry's, not its submenu's. */
} program_icon_t;

typedef struct {
    bruce_process_id_t process_id;
    char name[BRUCE_PROCESS_NAME_MAX];
    char icon[BRUCE_LAUNCHER_ENTRY_ICON_MAX];
    bruce_display_rect_t rect; /* With its frame, when not maximised. */
    bool minimised;
    bool maximised;
    bool alive;        /* Neither ending nor paused; Core shows only these. */
    uint64_t close_ms; /* Asked to close then; 0: not yet. */

    lv_obj_t *frame; /* Title bar and border; the app's part stays empty. */
    lv_obj_t *title;
    lv_obj_t *body; /* Under the app, seen until it draws. */
    lv_obj_t *maximise;
    lv_obj_t *task; /* Its button in the taskbar. */
    lv_obj_t *task_label;
} window_t;

/* Set by LVGL callbacks, done by the main loop: a callback can't delete its own button. */
typedef enum {
    ACTION_NONE,
    ACTION_MINIMISE,
    ACTION_MAXIMISE,
    ACTION_CLOSE,
    ACTION_TASK,
    ACTION_TASK_MENU,
    ACTION_START,
    ACTION_MENU_ROW,
    ACTION_ICON,
} action_t;

/* Where keys go. */
typedef enum { KEYS_APP, KEYS_PANEL, KEYS_MENU } keys_t;

typedef struct {
    int scale;
    int width, height; /* The screen. */
    int work_height;   /* Above the taskbar. */
    int title_height, border, title_button, grip;
    bool epaper;
    bool running;

    window_t *windows[DESKTOP_MAX_WINDOWS]; /* From the bottom to the top. */
    size_t window_count;
    window_t *focused;
    bool layout_dirty; /* The windows changed since the last display__set_tiles(). */
    bool refresh;      /* An app was started or closed: look at the processes now. */
    bool shown_before; /* The apps open at the start have their windows. */

    action_t action;
    window_t *action_window;
    size_t action_index;

    keys_t keys;
    lv_group_t *group; /* What the keys move through: the panel's or the menu's buttons. */
    lv_obj_t *icons, *frames;

    /* Taskbar. */
    lv_obj_t *panel, *start, *tasks, *tray, *clock;
    uint32_t tray_revision; /* What the tray shows. */
    int tray_battery;       /* Percent; -1: no battery. */
    bool tray_charging;

    /* Start menu, or a window's menu. */
    lv_obj_t *menu;        /* NULL while closed. */
    window_t *menu_window; /* Whose menu it is; NULL: the start menu. */
    bruce_launcher_tree_entry_t *entries;
    size_t entry_count;
    char path[BRUCE_LAUNCHER_TREE_MAX_DEPTH][BRUCE_LAUNCHER_ENTRY_LABEL_MAX];
    size_t path_depth;

    bruce_launcher_tree_entry_t *icon_entries;
    size_t icon_count;

    program_icon_t programs[DESKTOP_MAX_PROGRAMS];
    size_t program_count;
} desktop_t;

/* desktop.c */
lv_obj_t *desktop__box(lv_obj_t *parent);
void desktop__act(desktop_t *desktop, action_t action, window_t *window, size_t index);
void desktop__set_keys(desktop_t *desktop, keys_t keys);
void desktop__launch(desktop_t *desktop, const char *label, const char *command);

/* windows.c */
window_t *windows__find(desktop_t *desktop, bruce_process_id_t process_id);
bool windows__add(desktop_t *desktop, const bruce_process_snapshot_t *process, bool minimised);
void windows__remove(desktop_t *desktop, window_t *window);
void windows__focus(desktop_t *desktop, window_t *window); /* Shows it on top; NULL: none. */
void windows__minimise(desktop_t *desktop, window_t *window);
void windows__toggle_maximised(desktop_t *desktop, window_t *window);
void windows__set_rect(desktop_t *desktop, window_t *window, bruce_display_rect_t rect);
void windows__close(desktop_t *desktop, window_t *window);
bruce_display_rect_t windows__rect(const desktop_t *desktop, const window_t *window);
bruce_display_rect_t windows__content(const desktop_t *desktop, const window_t *window);
window_t *windows__at(const desktop_t *desktop, int x, int y);
bruce_display_tile_t windows__own(const lv_obj_t *obj); /* Its place, for the desktop's own pixels. */
void windows__apply(desktop_t *desktop);

/* panel.c */
void panel__create(desktop_t *desktop);
void panel__add_task(desktop_t *desktop, window_t *window);
void panel__update(desktop_t *desktop);
void panel__update_clock(desktop_t *desktop);

/* tray.c */
void tray__create(desktop_t *desktop);
void tray__update(desktop_t *desktop);

/* apps.c */
void apps__load_icons(desktop_t *desktop); /* Before the menu opens: it uses its path. */
void apps__describe(const desktop_t *desktop, const char *process_name, window_t *window);

/* menu.c */
size_t menu__load(desktop_t *desktop, size_t depth, bruce_launcher_tree_entry_t *entries);
void menu__open(desktop_t *desktop);
void menu__open_window(desktop_t *desktop, window_t *window);
void menu__close(desktop_t *desktop);
void menu__pick(desktop_t *desktop, size_t row);
void menu__back(desktop_t *desktop);
void menu__create_icons(desktop_t *desktop);
