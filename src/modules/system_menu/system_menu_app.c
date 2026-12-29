#include "system_menu_app.h"

#include "sdkconfig.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "core_sdk/app_config.h"
#include "core_sdk/app_runner.h"
#include "core_sdk/config.h"
#include "core_sdk/device.h"
#include "core_sdk/display.h"
#include "core_sdk/icon.h"
#include "core_sdk/input.h"
#include "core_sdk/memory.h"
#include "core_sdk/process.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"

#define SYSTEM_MENU__APP_NAME "menu"
#define SYSTEM_MENU__MAX_ITEMS 8
#define SYSTEM_MENU__TEXT_MAX 32
#define SYSTEM_MENU__ACTION_MAX 64
#define SYSTEM_MENU__CONFIG_MAX 1024
#define SYSTEM_MENU__ROW_H 42
#define SYSTEM_MENU__ICON_SIZE 20
#define SYSTEM_MENU__BAR_X 34
#define SYSTEM_MENU__BAR_RIGHT 40
#define SYSTEM_MENU__BAR_STEP 10

/* display__ui_scale(), read once when the menu opens: every size above
 * except BAR_STEP is multiplied by it. */
static int s_scale = 1;
#define SM_ROW_H (SYSTEM_MENU__ROW_H * s_scale)
#define SM_ICON (SYSTEM_MENU__ICON_SIZE * s_scale)
#define SM_BAR_X (SYSTEM_MENU__BAR_X * s_scale)
#define SM_BAR_RIGHT (SYSTEM_MENU__BAR_RIGHT * s_scale)

/* A menu item carrying an "items" array opens it as a page in the same overlay;
 * a Back entry is appended automatically. This is the Power button's submenu. */
#define SYSTEM_MENU__POWER_ITEM                                                    \
    "{\"icon\":\"power\",\"label\":\"Power\",\"items\":["                          \
    "{\"icon\":\"power\",\"label\":\"Power off\",\"action\":\"shutdown now\"},"     \
    "{\"icon\":\"sleep\",\"label\":\"Sleep\",\"action\":\"suspend\"},"             \
    "{\"icon\":\"rotate\",\"label\":\"Restart\",\"action\":\"reboot\"}]}"

/* Items whose action is "volume" or "brightness" are drawn as a slider filling
 * a row of its own; every run of other items shares one row of buttons. */
#if !CONFIG_BRUCE_TOUCH_EDGE_GESTURES
static const char *const SYSTEM_MENU__DEFAULT_ITEMS_JSON =
    "["
    "{\"icon\":\"cancel\",\"label\":\"Cancel\",\"action\":\"cancel\"},"
    "{\"icon\":\"keyboard-esc\",\"label\":\"Esc\",\"action\":\"input.esc\"},"
    "{\"icon\":\"keyboard-return\",\"label\":\"Enter\",\"action\":\"input.enter\"},"
    "{\"icon\":\"arrange-bring-forward\",\"label\":\"Switch\",\"action\":\"process.preview\"},"
    "{\"icon\":\"apps\",\"label\":\"Launcher\",\"action\":\"launcher\"}," SYSTEM_MENU__POWER_ITEM
    "]";
#endif

static const char *const SYSTEM_MENU__DEFAULT_EPAPER_ITEMS_JSON =
    "["
    "{\"icon\":\"volume-high\",\"action\":\"volume\"},"
    "{\"icon\":\"brightness\",\"action\":\"brightness\"},"
    "{\"icon\":\"dither\",\"label\":\"Dither\",\"action\":\"display.dither\"},"
    "{\"icon\":\"rotate\",\"label\":\"Rotate\",\"action\":\"display.rotate\"}," SYSTEM_MENU__POWER_ITEM
    "]";

#if CONFIG_BRUCE_TOUCH_EDGE_GESTURES
/* Touchscreens, as the T-Deck MAX's minus dithering: the screen's own edge
 * swipes are Esc and the launcher (input_touch.c), so the menu keeps the
 * settings and power. */
static const char *const SYSTEM_MENU__DEFAULT_TOUCH_ITEMS_JSON =
    "["
    "{\"icon\":\"volume-high\",\"action\":\"volume\"},"
    "{\"icon\":\"brightness\",\"action\":\"brightness\"},"
    "{\"icon\":\"rotate\",\"label\":\"Rotate\",\"action\":\"display.rotate\"}," SYSTEM_MENU__POWER_ITEM
    "]";
#endif

static const char *const s_dither_names[BRUCE_DISPLAY_DITHER_COUNT] = {
    "Threshold", "Bayer 2", "Bayer 4", "Noise", "Blue", "Atkinson"};

typedef struct {
    char icon[SYSTEM_MENU__TEXT_MAX];
    char label[SYSTEM_MENU__TEXT_MAX];
    char action[SYSTEM_MENU__ACTION_MAX];
    char *submenu; /* If set, the item opens a page built from this JSON array. */
    bool bar;
    int value; /* A bar's 0..100. */
    int row;
    int x;
    int w;
} system_menu__item_t;

static void system_menu__copy_json_string(cJSON *object, const char *key, char *out, size_t capacity) {
    cJSON *value = cJSON_GetObjectItemCaseSensitive(object, key);
    const char *text = cJSON_IsString(value) && value->valuestring != NULL ? value->valuestring : "";
    snprintf(out, capacity, "%s", text);
}

/* Turns a parsed JSON array of item objects into laid-out item structs. */
static size_t system_menu__fill(cJSON *root, system_menu__item_t *items, size_t capacity) {
    size_t count = 0;
    cJSON *item;
    cJSON_ArrayForEach(item, root) {
        if (count >= capacity) break;
        if (!cJSON_IsObject(item)) continue;
        system_menu__item_t *entry = &items[count];
        entry->submenu = NULL;
        system_menu__copy_json_string(item, "icon", entry->icon, sizeof(entry->icon));
        system_menu__copy_json_string(item, "label", entry->label, sizeof(entry->label));
        system_menu__copy_json_string(item, "action", entry->action, sizeof(entry->action));
        /* An item with an "items" array opens that array as a submenu page. */
        cJSON *children = cJSON_GetObjectItemCaseSensitive(item, "items");
        if (cJSON_IsArray(children)) {
            if (entry->label[0] == '\0') continue; /* a submenu still needs a label */
            entry->submenu = cJSON_PrintUnformatted(children);
            if (entry->submenu == NULL) continue;
            ++count;
            continue;
        }
        if (entry->action[0] == '\0') continue;
        if (strcmp(entry->action, "volume") == 0) {
            entry->bar = true;
            entry->value = config__get_sound_volume();
        } else if (strcmp(entry->action, "brightness") == 0) {
            entry->bar = true;
            entry->value = config__get_display_brightness();
        } else if (entry->label[0] == '\0') {
            continue;
        }
        ++count;
    }
    return count;
}

/* Parses a JSON array string into items (used for submenu pages). */
static size_t system_menu__load_json(const char *json, system_menu__item_t *items, size_t capacity) {
    cJSON *root = cJSON_Parse(json);
    size_t count = cJSON_IsArray(root) ? system_menu__fill(root, items, capacity) : 0;
    cJSON_Delete(root);
    return count;
}

/* Releases the serialized submenu JSON each item may own. */
static void system_menu__free_items(system_menu__item_t *items, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (items[i].submenu != NULL) {
            cJSON_free(items[i].submenu);
            items[i].submenu = NULL;
        }
    }
}

static size_t system_menu__load_items(system_menu__item_t *items, size_t capacity) {
    const char *defaults = display__is_epaper() ? SYSTEM_MENU__DEFAULT_EPAPER_ITEMS_JSON
#if CONFIG_BRUCE_TOUCH_EDGE_GESTURES
                                                : SYSTEM_MENU__DEFAULT_TOUCH_ITEMS_JSON;
#else
                                                : SYSTEM_MENU__DEFAULT_ITEMS_JSON;
#endif
    char *json = memory__malloc(SYSTEM_MENU__CONFIG_MAX);
    if (json == NULL) return 0;
    bool configured =
        app_config__get_json(SYSTEM_MENU__APP_NAME, "items", defaults, json, SYSTEM_MENU__CONFIG_MAX);
    if (!configured) (void)app_config__set_json(SYSTEM_MENU__APP_NAME, "items", defaults);

    cJSON *root = cJSON_Parse(json);
    memory__free(json);
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        root = cJSON_Parse(defaults);
    }

    size_t count = system_menu__fill(root, items, capacity);
    cJSON_Delete(root);
    return count;
}

/* Gives every item its row and cell; returns the number of rows. */
static int system_menu__layout(system_menu__item_t *items, size_t count, int width) {
    int rows = 0;
    for (size_t i = 0; i < count;) {
        size_t end = i + 1;
        if (!items[i].bar) {
            while (end < count && !items[end].bar) ++end;
        }
        int cells = (int)(end - i);
        for (size_t j = i; j < end; ++j) {
            int cell = (int)(j - i);
            items[j].row = rows;
            items[j].x = cell * width / cells;
            items[j].w = (cell + 1) * width / cells - items[j].x;
        }
        ++rows;
        i = end;
    }
    return rows;
}

static void system_menu__draw_bar(const system_menu__item_t *item, bool active) {
    int k = s_scale;
    int y = item->row * SM_ROW_H;
    uint16_t primary = config__get_color_primary();
    uint16_t surface = config__get_color_surface();
    uint16_t text = config__get_color_text();
    if (active) (void)display__draw_rect(k, y + k, item->w - 2 * k, SM_ROW_H - 2 * k, primary);

    const bruce_icon_t *icon = icon__get(item->icon);
    if (icon != NULL) {
        (void)display__draw_bitmap_scaled(
            8 * k, y + (SM_ROW_H - SM_ICON) / 2, icon->bits, icon->width, icon->height, SM_ICON, SM_ICON, text
        );
    }
    int bar_w = item->w - SM_BAR_X - SM_BAR_RIGHT;
    int bar_y = y + SM_ROW_H / 2 - 5 * k;
    (void)display__draw_rect(SM_BAR_X, bar_y, bar_w, 10 * k, text);
    (void)display__fill_rect(SM_BAR_X + 2 * k, bar_y + 2 * k, (bar_w - 4 * k) * item->value / 100, 6 * k, primary);

    char label[8];
    snprintf(label, sizeof(label), "%d%%", item->value);
    (void)display__set_text_color(text);
    (void)display__set_text_bg_color(surface);
    (void)display__set_text_size(k);
    int label_y = y + SM_ROW_H / 2 - 4 * k;
    (void)display__draw_centre_string(label, item->w - SM_BAR_RIGHT / 2, label_y);
}

static void system_menu__draw_button(const system_menu__item_t *item, bool active) {
    int k = s_scale;
    int y = item->row * SM_ROW_H;
    uint16_t primary = config__get_color_primary();
    uint16_t background = config__get_color_background();
    uint16_t surface = config__get_color_surface();
    uint16_t text = config__get_color_text();
    uint16_t fg = active ? background : text;
    uint16_t bg = active ? primary : surface;
    if (active) (void)display__fill_rect(item->x + k, y + 2 * k, item->w - 2 * k, SM_ROW_H - 4 * k, bg);

    const char *label = item->label;
    if (strcmp(item->action, "display.dither") == 0) {
        int dither = config__get_display_dither();
        if (dither >= 0 && dither < BRUCE_DISPLAY_DITHER_COUNT) label = s_dither_names[dither];
    }
    const bruce_icon_t *icon = icon__get(item->icon);
    if (icon != NULL) {
        (void)display__draw_bitmap_scaled(
            item->x + (item->w - SM_ICON) / 2, y + 4 * k, icon->bits, icon->width, icon->height, SM_ICON, SM_ICON,
            fg
        );
    } else {
        char fallback[2] = {label[0], '\0'};
        (void)display__set_text_color(fg);
        (void)display__set_text_bg_color(bg);
        (void)display__set_text_size(2 * k);
        (void)display__draw_centre_string(fallback, item->x + item->w / 2, y + 6 * k);
    }
    (void)display__set_text_color(fg);
    (void)display__set_text_bg_color(bg);
    (void)display__set_text_size(k);
    (void)display__draw_centre_string(label, item->x + item->w / 2, y + SM_ROW_H - 13 * k);
}

static bruce_result_t system_menu__draw(
    bruce_display_overlay_id_t overlay, const system_menu__item_t *items, size_t count, int rows,
    int selected, const char *status
) {
    bruce_result_t result = display__overlay_begin(overlay);
    if (result != BRUCE_OK) return result;

    int width = display__screen_width();
    int height = rows * SM_ROW_H;
    uint16_t primary = config__get_color_primary();
    uint16_t background = config__get_color_background();
    (void)display__fill_screen(config__get_color_surface());
    (void)display__fill_rect(0, height - s_scale, width, s_scale, primary);

    for (size_t i = 0; i < count; ++i) {
        if (items[i].bar) system_menu__draw_bar(&items[i], (int)i == selected);
        else system_menu__draw_button(&items[i], (int)i == selected);
    }

    if (status != NULL && status[0] != '\0') {
        (void)display__set_text_color(primary);
        (void)display__set_text_bg_color(background);
        (void)display__set_text_size(s_scale);
        (void)display__draw_centre_string(status, width / 2, height / 2);
    }
    return display__overlay_end(overlay);
}

static void system_menu__set_bar(system_menu__item_t *item, int value, bool save) {
    item->value = value < 0 ? 0 : value > 100 ? 100 : value;
    if (strcmp(item->action, "volume") == 0) {
        if (save) (void)config__set_sound_volume(item->value);
    } else {
        (void)display__set_brightness((uint8_t)(item->value * 255 / 100));
        if (save) (void)config__set_display_brightness(item->value);
    }
}

static int system_menu__bar_value(const system_menu__item_t *item, int x) {
    int bar_w = item->w - SM_BAR_X - SM_BAR_RIGHT;
    return (x - SM_BAR_X) * 100 / (bar_w > 0 ? bar_w : 1);
}

static int system_menu__run_action(const char *action) {
    if (strcmp(action, "cancel") == 0) return BRUCE_ERR_CANCELLED;
    if (strcmp(action, "input.esc") == 0) {
        bruce_result_t result = process__to_background();
        if (result != BRUCE_OK) return result;
        const bruce_input_event_t event = {
            .type = BRUCE_INPUT_KEY,
            .action = BRUCE_INPUT_PRESS,
            .code = BRUCE_INPUT_CODE_BACK,
            .value = -1,
        };
        return input__inject(&event);
    }
    if (strcmp(action, "input.enter") == 0) {
        bruce_result_t result = process__to_background();
        if (result != BRUCE_OK) return result;
        const bruce_input_event_t event = {
            .type = BRUCE_INPUT_KEY,
            .action = BRUCE_INPUT_PRESS,
            .code = BRUCE_INPUT_CODE_SELECT,
            .value = BRUCE_INPUT_CODE_SELECT,
        };
        return input__inject(&event);
    }
    if (strcmp(action, "process.next") == 0 || strcmp(action, "process.previous") == 0) {
        /* The menu is a temporary foreground process. Remove it before choosing
         * a neighbor so the process that opened the menu becomes the anchor,
         * rather than selecting according to the menu's recycled slot. */
        bruce_result_t result = process__to_background();
        if (result != BRUCE_OK) return result;
        result = strcmp(action, "process.next") == 0 ? process__switch_next() : process__switch_previous();
        return result == BRUCE_ERR_NOT_FOUND ? BRUCE_OK : result;
    }
    if (strcmp(action, "process.preview") == 0)
        return app_runner__run_command("GUI=1 process preview", BRUCE_LAUNCH_FOREGROUND);
    if (strcmp(action, "launcher") == 0)
        return app_runner__run_command("GUI=1 launcher", BRUCE_LAUNCH_FOREGROUND);
    if (strcmp(action, "display.rotate") == 0) {
        int turns = (config__get_display_rotation() & 3) == 0 ? 1 : 0;
        bruce_result_t result = config__set_display_rotation(turns);
        return result == BRUCE_OK ? display__set_rotation((uint8_t)turns) : result;
    }
    /* These keep the picture an e-paper panel shows; let it drop the menu first. */
    if (strcmp(action, "suspend") == 0 || strncmp(action, "shutdown", 8) == 0) {
        (void)display__wait_shown(3000);
    }
    if (strcmp(action, "device.power_off") == 0) {
        (void)display__wait_shown(3000);
        return device__power_off(0);
    }
    return app_runner__run_command(action, BRUCE_LAUNCH_FOREGROUND);
}

int system_menu_app_main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        stdio__printf("Open the system menu.\n");
        return BRUCE_OK;
    }

    /* Two pages that share one overlay: the main menu and the power submenu.
     * The loop draws whichever is active through items/count/rows/height. */
    system_menu__item_t *main_items = memory__calloc(SYSTEM_MENU__MAX_ITEMS, sizeof(*main_items));
    system_menu__item_t *sub_items = memory__calloc(SYSTEM_MENU__MAX_ITEMS, sizeof(*sub_items));
    if (main_items == NULL || sub_items == NULL) {
        memory__free(main_items);
        memory__free(sub_items);
        return BRUCE_ERR_NO_MEMORY;
    }
    size_t main_count = system_menu__load_items(main_items, SYSTEM_MENU__MAX_ITEMS);
    if (main_count == 0) {
        memory__free(main_items);
        memory__free(sub_items);
        return BRUCE_ERR_NOT_FOUND;
    }
    s_scale = display__ui_scale();
    int width = display__screen_width();
    int main_rows = system_menu__layout(main_items, main_count, width);
    int main_height = main_rows * SM_ROW_H;
    size_t sub_count = 0; /* The submenu page is built on demand from an item. */

    /* The active page. A submenu is a single row of buttons, never taller than
     * the main menu, so the overlay is created at the main height. */
    system_menu__item_t *items = main_items;
    size_t count = main_count;
    int rows = main_rows;
    int height = main_height;

    bruce_display_overlay_id_t overlay = BRUCE_DISPLAY_OVERLAY_ID_INVALID;
    bruce_result_t overlay_result = display__overlay_create(0, 0, width, main_height, &overlay);
    if (overlay_result != BRUCE_OK) {
        system_menu__free_items(main_items, main_count);
        memory__free(main_items);
        memory__free(sub_items);
        return overlay_result;
    }

    /* On touch screens nothing is highlighted until a key is pressed. */
    int selected = input__has_touch() ? -1 : 0;
    int dragging = -1; /* The bar a finger is on. */
    /* Only touches that start once the menu is open count: the swipe down
     * that opened it ends with a release where the finger stopped, often
     * on an item, and that must not run it. */
    bool touch_started = false;
    int run = -1;      /* The item to run next. */
    char status[48] = {0};
    bool redraw = true;
    bool overlay_shown = false;
    bruce_result_t result = BRUCE_OK;
    while (process__current_signal() == 0) {
        if (redraw) {
            bruce_result_t draw = system_menu__draw(overlay, items, count, rows, selected, status);
            if (draw == BRUCE_ERR_BUSY) {
                (void)runtime__delay(20);
                continue;
            }
            if (draw != BRUCE_OK) {
                result = draw;
                break;
            }
            if (!overlay_shown) {
                result = display__overlay_show(overlay);
                if (result != BRUCE_OK) break;
                overlay_shown = true;
            }
            redraw = false;
        }

        bruce_input_event_t event;
        bruce_result_t input = input__read(&event, 100);
        if (input == BRUCE_ERR_NOT_FOREGROUND) break;
        if (input != BRUCE_OK) continue;

        if (event.code == BRUCE_INPUT_CODE_TOUCH) {
            if (event.action == BRUCE_INPUT_PRESS) touch_started = true;
            else if (!touch_started) continue;
            int row = event.y / SM_ROW_H;
            int hit = -1;
            for (size_t i = 0; i < count; ++i) {
                bool inside = event.x >= items[i].x && event.x < items[i].x + items[i].w;
                if (items[i].row == row && inside) hit = (int)i;
            }
            if (event.action == BRUCE_INPUT_PRESS) {
                if (event.y >= height) break; /* A tap outside the menu closes it. */
                dragging = hit >= 0 && items[hit].bar ? hit : -1;
            }
            if (dragging >= 0) {
                bool release = event.action == BRUCE_INPUT_RELEASE;
                int value = system_menu__bar_value(&items[dragging], event.x);
                system_menu__set_bar(&items[dragging], value, release);
                if (release) dragging = -1;
                redraw = true;
            } else if (event.action == BRUCE_INPUT_RELEASE && hit >= 0 && event.y < height) {
                run = hit;
            }
        } else if (event.action == BRUCE_INPUT_PRESS) {
            status[0] = '\0';
            bool on_bar = selected >= 0 && items[selected].bar;
            if (event.code == BRUCE_INPUT_CODE_BACK || event.code == BRUCE_INPUT_CODE_BUTTON_B ||
                event.code == BRUCE_INPUT_CODE_MENU) {
                if (items == sub_items) {
                    /* Back on the submenu returns to the main page. */
                    items = main_items;
                    count = main_count;
                    rows = main_rows;
                    height = main_height;
                    selected = 0;
                    redraw = true;
                    continue;
                }
                break;
            }
            if (on_bar && (event.code == BRUCE_INPUT_CODE_LEFT || event.code == BRUCE_INPUT_CODE_RIGHT)) {
                int step = SYSTEM_MENU__BAR_STEP;
                if (event.code == BRUCE_INPUT_CODE_LEFT) step = -step;
                system_menu__set_bar(&items[selected], items[selected].value + step, true);
            } else if (event.code == BRUCE_INPUT_CODE_LEFT || event.code == BRUCE_INPUT_CODE_UP ||
                       event.code == BRUCE_INPUT_CODE_PREV) {
                selected = selected <= 0 ? (int)count - 1 : selected - 1;
            } else if (event.code == BRUCE_INPUT_CODE_RIGHT || event.code == BRUCE_INPUT_CODE_DOWN ||
                       event.code == BRUCE_INPUT_CODE_NEXT) {
                selected = (selected + 1) % (int)count;
            } else if ((event.code == BRUCE_INPUT_CODE_SELECT || event.code == BRUCE_INPUT_CODE_BUTTON_A) &&
                       selected >= 0 && !items[selected].bar) {
                run = selected;
            }
            redraw = true;
        }
        if (run < 0) continue;

        system_menu__item_t *chosen = &items[run];
        const char *action = chosen->action;
        run = -1;
        redraw = true;
        /* An item with inline "items" opens them as a page in the same overlay,
         * with an automatic Back entry; no overlay hide. */
        if (chosen->submenu != NULL) {
            /* Copy the JSON first: rebuilding sub_items frees this string when
             * the chosen item already lives on the submenu page. */
            size_t len = strlen(chosen->submenu) + 1;
            char *json = memory__malloc(len);
            if (json == NULL) continue;
            memcpy(json, chosen->submenu, len);
            system_menu__free_items(sub_items, sub_count);
            sub_count = system_menu__load_json(json, sub_items, SYSTEM_MENU__MAX_ITEMS - 1);
            memory__free(json);
            system_menu__item_t *back = &sub_items[sub_count];
            memset(back, 0, sizeof(*back));
            snprintf(back->icon, sizeof(back->icon), "arrow-left");
            snprintf(back->label, sizeof(back->label), "Back");
            snprintf(back->action, sizeof(back->action), "menu.back");
            ++sub_count;
            items = sub_items;
            count = sub_count;
            rows = system_menu__layout(sub_items, sub_count, width);
            height = rows * SM_ROW_H;
            selected = input__has_touch() ? -1 : 0;
            continue;
        }
        if (strcmp(action, "display.dither") == 0) {
            /* Stays open, so the effect can be watched. */
            (void)config__set_display_dither((config__get_display_dither() + 1) % BRUCE_DISPLAY_DITHER_COUNT);
            continue;
        }
        /* Return to the main page from a submenu (no overlay hide). */
        if (strcmp(action, "menu.back") == 0) {
            items = main_items;
            count = main_count;
            rows = main_rows;
            height = main_height;
            selected = input__has_touch() ? -1 : 0;
            continue;
        }
        /* Actions may open a full-screen dialog. The menu's overlay sits
         * above that dialog until it is hidden explicitly. */
        if (overlay_shown) {
            bruce_result_t hide_result = display__overlay_hide(overlay);
            if (hide_result != BRUCE_OK) {
                snprintf(status, sizeof(status), "%s", result__to_string(hide_result));
                continue;
            }
            overlay_shown = false;
        }
        int action_result = system_menu__run_action(action);
        if (action_result == BRUCE_OK || action_result == BRUCE_ERR_CANCELLED) break;
        snprintf(status, sizeof(status), "%s", result__to_string(action_result));
    }
    if (dragging >= 0) system_menu__set_bar(&items[dragging], items[dragging].value, true);
    (void)display__overlay_destroy(overlay);
    system_menu__free_items(main_items, main_count);
    system_menu__free_items(sub_items, sub_count);
    memory__free(main_items);
    memory__free(sub_items);
    return result;
}
