#include "bruce_launcher_menu.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "core_sdk/config.h"
#include "core_sdk/manifest.h"
#include "core_sdk/memory.h"
#include "core_sdk/notification.h"
#include "core_sdk/result.h"
#include "core_sdk/storage.h"
#include "core_sdk/wifi.h"
#include "embedded_resources.h"

#define BRUCE_LAUNCHER_CONFIG_PATH "/config/launcher.conf"
#define BRUCE_LAUNCHER_JSON_MAX 8192
#define BRUCE_LAUNCHER_MAX_DEPTH 4
#define BRUCE_LAUNCHER_TITLE "Main Menu"

typedef struct {
    uint8_t *next;
    size_t remaining;
} bruce_launcher_menu_arena_t;

/* bruce_launcher loads exactly one menu tree at a time (load, run, free), so
 * a single pointer is enough to release its memory__external_malloc()
 * allocation later. */
static const void *s_menu_data;

/* Default launcher configuration written when /config/launcher.json is
 * missing. Sourced from embedded_resources/json/launcher.json at build time;
 * edit that file, not this line -- see modules/bruce_launcher/embedded_resources.h. */
static const char *BRUCE_LAUNCHER_DEFAULT_JSON = json_launcher_json;

static void bruce_launcher__parse_label(
    const char *source, char *label, size_t label_size, char *icon_name, size_t icon_name_size
) {
    const char *separator = strrchr(source, '@');
    size_t label_length = separator != NULL ? (size_t)(separator - source) : strlen(source);
    if (label_length >= label_size) label_length = label_size - 1;
    memcpy(label, source, label_length);
    label[label_length] = '\0';

    if (icon_name == NULL || icon_name_size == 0) return;
    icon_name[0] = '\0';
    if (separator == NULL || separator[1] == '\0') return;
    strncpy(icon_name, separator + 1, icon_name_size - 1);
    icon_name[icon_name_size - 1] = '\0';
}

static bruce_launcher_entry_t *bruce_launcher__menu_entries_mut(bruce_launcher_menu_t *menu) {
    return menu->capacity > 0 ? (bruce_launcher_entry_t *)(menu + 1) : NULL;
}

const bruce_launcher_entry_t *bruce_launcher__menu_entries(const bruce_launcher_menu_t *menu) {
    return menu->capacity > 0 ? (const bruce_launcher_entry_t *)(menu + 1) : NULL;
}

const bruce_launcher_menu_t *
bruce_launcher__entry_submenu(const bruce_launcher_menu_t *menu, const bruce_launcher_entry_t *entry) {
    if (entry->kind != BRUCE_LAUNCHER_ENTRY_SUBMENU) return NULL;
    return (const bruce_launcher_menu_t *)((const uint8_t *)menu + entry->submenu_offset);
}

static bruce_launcher_menu_t *bruce_launcher__menu_create(
    bruce_launcher_menu_arena_t *arena, const char *title, bool is_root, int capacity
) {
    size_t entries_size = (size_t)capacity * sizeof(bruce_launcher_entry_t);
    size_t allocation_size = sizeof(bruce_launcher_menu_t) + entries_size;
    if (arena == NULL || allocation_size > arena->remaining) return NULL;

    bruce_launcher_menu_t *menu = (bruce_launcher_menu_t *)arena->next;
    arena->next += allocation_size;
    arena->remaining -= allocation_size;

    bruce_launcher__parse_label(title, menu->title, sizeof(menu->title), NULL, 0);
    menu->capacity = capacity;
    menu->is_root = is_root;
    return menu;
}

/* "Instant boot"/"WiFi on startup" (see config_app.c's own identically
 * named #defines) aren't their own stored settings -- each is really just
 * whether one specific line is present in the startup app list. Duplicated
 * here rather than shared via a header: it's two string literals, and this
 * is the only other place that needs them. */
#define BRUCE_LAUNCHER_BOOTANIMATION_STARTUP_CMD "BG=0 bootanimation"
#define BRUCE_LAUNCHER_WIFI_STARTUP_CMD "wifi on"

static bool bruce_launcher__startup_has(const char *command) {
    const bruce_config_startup_apps_t *apps = config__get_startup_apps();
    if (apps == NULL) return false;
    for (size_t i = 0; i < apps->count; ++i) {
        if (strcmp(apps->items[i], command) == 0) return true;
    }
    return false;
}

/* Entries whose action toggles carry a "$NAME" placeholder as their label in
 * launcher.json and get their text resolved here, at render time rather than
 * at parse time: the menu tree is parsed once per launcher session and then
 * mapped read-only, so a label baked in at load would still read "Connect
 * WiFi" after the user connected. Every substitution is a string literal, so
 * the returned pointer outlives the caller either way. */
const char *bruce_launcher__entry_label(const bruce_launcher_entry_t *entry) {
    if (entry == NULL) return "";
    if (strcmp(entry->label, "$WIFI_CONNECT_TEXT") == 0) {
        return wifi__is_connected() ? "Disconnect WiFi" : "Connect WiFi";
    }
    if (strcmp(entry->label, "$WIFI_AP_CONNECT_TEXT") == 0) {
        return wifi__is_ap_running() ? "Stop AP" : "Start AP";
    }
    if (strcmp(entry->label, "$INSTANT_BOOT_TEXT") == 0) {
        return bruce_launcher__startup_has(BRUCE_LAUNCHER_BOOTANIMATION_STARTUP_CMD) ? "Instant Boot: OFF"
                                                                                      : "Instant Boot: ON";
    }
    if (strcmp(entry->label, "$WIFI_STARTUP_TEXT") == 0) {
        return bruce_launcher__startup_has(BRUCE_LAUNCHER_WIFI_STARTUP_CMD) ? "WiFi on Startup: ON"
                                                                            : "WiFi on Startup: OFF";
    }
    return entry->label;
}

/* menu is the pointer returned by menu_load(); the allocation behind it is
 * released via the pointer load() stashed in s_menu_data. */
void bruce_launcher__menu_free(bruce_launcher_menu_t *menu) {
    if (menu == NULL) return;
    (void)memory__external_free(s_menu_data);
    s_menu_data = NULL;
}

static bool
bruce_launcher__menu_add_command(bruce_launcher_menu_t *menu, const char *label, const char *command) {
    if (menu->entry_count >= menu->capacity) return false;
    bruce_launcher_entry_t *entry = &bruce_launcher__menu_entries_mut(menu)[menu->entry_count++];
    bruce_launcher__parse_label(
        label, entry->label, sizeof(entry->label), entry->icon_name, sizeof(entry->icon_name)
    );
    strncpy(entry->command, command, sizeof(entry->command) - 1);
    entry->kind = BRUCE_LAUNCHER_ENTRY_COMMAND;
    return true;
}

/* submenu is always allocated later in the arena's bump sequence than its
 * containing menu (menu is created before any of its children), so the
 * offset is always positive and stays valid after the arena is relocated
 * into external memory verbatim. */
static bool bruce_launcher__menu_add_submenu(
    bruce_launcher_menu_t *menu, const char *label, bruce_launcher_menu_t *submenu
) {
    if (menu->entry_count >= menu->capacity) return false;
    bruce_launcher_entry_t *entry = &bruce_launcher__menu_entries_mut(menu)[menu->entry_count++];
    bruce_launcher__parse_label(
        label, entry->label, sizeof(entry->label), entry->icon_name, sizeof(entry->icon_name)
    );
    entry->submenu_offset = (uint32_t)((uint8_t *)submenu - (uint8_t *)menu);
    entry->kind = BRUCE_LAUNCHER_ENTRY_SUBMENU;
    return true;
}

static bool bruce_launcher__menu_add_back(bruce_launcher_menu_t *menu) {
    if (menu->entry_count >= menu->capacity) return false;
    bruce_launcher_entry_t *entry = &bruce_launcher__menu_entries_mut(menu)[menu->entry_count++];
    strncpy(entry->label, "Back", sizeof(entry->label) - 1);
    entry->kind = BRUCE_LAUNCHER_ENTRY_BACK;
    return true;
}

static char *bruce_launcher__read_file(const char *path) {
    bruce_file_id_t file;
    if (storage__open(path, BRUCE_STORAGE_OPEN_READ, &file) != BRUCE_OK) return NULL;

    uint64_t file_size = 0;
    bruce_result_t result = storage__seek(file, 0, SEEK_END, &file_size);
    if (result == BRUCE_OK && file_size >= BRUCE_LAUNCHER_JSON_MAX) result = BRUCE_ERR_RESOURCE_LIMIT;
    if (result == BRUCE_OK) result = storage__seek(file, 0, SEEK_SET, NULL);
    if (result != BRUCE_OK) {
        storage__close(file);
        return NULL;
    }

    size_t size = (size_t)file_size;
    char *buffer = (char *)memory__malloc(size + 1u);
    if (buffer == NULL) {
        storage__close(file);
        return NULL;
    }

    size_t total = 0;
    while (total < size) {
        size_t chunk = 0;
        result = storage__read(file, buffer + total, size - total, &chunk);
        if (result != BRUCE_OK || chunk == 0) break;
        total += chunk;
    }
    storage__close(file);
    if (result != BRUCE_OK || total != size) {
        memory__free(buffer);
        return NULL;
    }
    buffer[total] = '\0';
    return buffer;
}

static bool bruce_launcher__write_default_config(void) {
    bruce_file_id_t file;
    bruce_result_t result = storage__open(
        BRUCE_LAUNCHER_CONFIG_PATH,
        BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE | BRUCE_STORAGE_OPEN_TRUNCATE,
        &file
    );
    if (result != BRUCE_OK) return false;

    size_t length = strlen(BRUCE_LAUNCHER_DEFAULT_JSON);
    size_t written = 0;
    result = storage__write(file, BRUCE_LAUNCHER_DEFAULT_JSON, length, &written);
    storage__close(file);
    return result == BRUCE_OK && written == length;
}

bool bruce_launcher__menu_restore_default(void) { return bruce_launcher__write_default_config(); }

/* A JSON command value starting with '/' is ambiguous: app_runner__run_command()
 * (core/app_runner/app_runner.c) resolves a leading '/' word as a direct
 * path launch, so it's a perfectly good command for one specific app/file,
 * but this loader also uses a leading '/' to recognize a *directory* to
 * auto-populate a submenu from (see bruce_launcher__discover_apps() below).
 * Telling them apart here -- rather than always assuming "directory" --
 * keeps a single file's path working as a plain launchable command instead
 * of silently becoming a (likely empty, since storage__list() fails on a
 * file) auto-discovery submenu. */
static bool bruce_launcher__value_is_directory(const char *path) {
    size_t count = 0;
    return storage__list(path, NULL, 0, &count) == BRUCE_OK;
}

static int bruce_launcher__discover_apps(bruce_launcher_menu_t *menu, const char *path) {
    bruce_storage_entry_t *entries =
        (bruce_storage_entry_t *)memory__malloc(sizeof(*entries) * BRUCE_LAUNCHER_MAX_ENTRIES);
    if (entries == NULL) return 0;

    size_t count = 0;
    if (storage__list(path, entries, BRUCE_LAUNCHER_MAX_ENTRIES, &count) != BRUCE_OK) {
        memory__free(entries);
        return 0;
    }

    int added = 0;
    for (size_t i = 0; i < count && (menu == NULL || menu->entry_count + 1 < menu->capacity); ++i) {
        if (entries[i].type != BRUCE_STORAGE_ENTRY_FILE) continue;

        char full_path[BRUCE_STORAGE_PATH_MAX];
        int printed = snprintf(full_path, sizeof(full_path), "%s/%s", path, entries[i].name);
        if (printed < 0 || (size_t)printed >= sizeof(full_path)) continue;

        char *json = manifest__inspect_path(full_path);
        bruce_manifest_t *manifest = NULL;
        if (json != NULL) {
            manifest = manifest__parse(json, strlen(json));
            memory__free(json);
        }
        if (manifest == NULL) {
            bruce_app_inspection_t *inspection = manifest__inspect_wasm(full_path);
            if (inspection == NULL) continue;
            if (menu == NULL ||
                bruce_launcher__menu_add_command(menu, inspection->manifest.app_name, full_path)) {
                added++;
            }
            memory__free(inspection);
            continue;
        }

        if (menu == NULL || bruce_launcher__menu_add_command(menu, manifest->app_name, full_path)) {
            added++;
        }
        memory__free(manifest);
    }

    memory__free(entries);
    return added;
}

static int bruce_launcher__discovered_menu_capacity(const char *path) {
    int capacity = bruce_launcher__discover_apps(NULL, path);
    if (capacity >= BRUCE_LAUNCHER_MAX_ENTRIES) capacity = BRUCE_LAUNCHER_MAX_ENTRIES - 1;
    return capacity + 1;
}

static bruce_launcher_menu_t *bruce_launcher__parse_json_object(
    bruce_launcher_menu_arena_t *arena, cJSON *root, const char *title, bruce_launcher_menu_t *parent,
    int depth
);

static int bruce_launcher__json_entry_count(cJSON *root, bool include_back, int depth) {
    int count = include_back ? 1 : 0;
    cJSON *child;
    cJSON_ArrayForEach(child, root) {
        bool is_command = cJSON_IsString(child) && child->valuestring != NULL;
        bool is_submenu = cJSON_IsObject(child) && depth < BRUCE_LAUNCHER_MAX_DEPTH;
        if (child->string != NULL && (is_command || is_submenu)) count++;
        if (count >= BRUCE_LAUNCHER_MAX_ENTRIES) break;
    }
    return count;
}

static size_t bruce_launcher__json_allocation_size(cJSON *root, bool include_back, int depth) {
    int capacity = bruce_launcher__json_entry_count(root, include_back, depth);
    size_t size = sizeof(bruce_launcher_menu_t) + (size_t)capacity * sizeof(bruce_launcher_entry_t);
    int child_limit = capacity - (include_back ? 1 : 0);
    int child_count = 0;

    cJSON *child;
    cJSON_ArrayForEach(child, root) {
        bool is_command = cJSON_IsString(child) && child->valuestring != NULL;
        bool is_submenu = cJSON_IsObject(child) && depth < BRUCE_LAUNCHER_MAX_DEPTH;
        if (child->string == NULL || (!is_command && !is_submenu)) continue;
        if (child_count >= child_limit) break;
        child_count++;

        size_t child_size = 0;
        if (is_command && child->valuestring[0] == '/' && bruce_launcher__value_is_directory(child->valuestring)) {
            int capacity = bruce_launcher__discovered_menu_capacity(child->valuestring);
            /* Carry the preflight result on the temporary JSON node into arena construction. */
            child->valueint = capacity;
            child_size = sizeof(bruce_launcher_menu_t) + (size_t)capacity * sizeof(bruce_launcher_entry_t);
        } else if (is_submenu) {
            child_size = bruce_launcher__json_allocation_size(child, true, depth + 1);
        }
        if (child_size > SIZE_MAX - size) return 0;
        size += child_size;
    }
    return size;
}

static bool bruce_launcher__parse_json_value(
    bruce_launcher_menu_arena_t *arena, bruce_launcher_menu_t *menu, const char *key, cJSON *value, int depth
) {
    if (cJSON_IsString(value) && value->valuestring != NULL) {
        if (value->valuestring[0] != '/' || !bruce_launcher__value_is_directory(value->valuestring)) {
            return bruce_launcher__menu_add_command(menu, key, value->valuestring);
        }
        bruce_launcher_menu_t *submenu = bruce_launcher__menu_create(arena, key, false, value->valueint);
        if (submenu == NULL) return false;
        submenu->generated = true;
        (void)bruce_launcher__discover_apps(submenu, value->valuestring);
        (void)bruce_launcher__menu_add_back(submenu);
        if (bruce_launcher__menu_add_submenu(menu, key, submenu)) return true;
        return false;
    }

    if (cJSON_IsObject(value) && depth < BRUCE_LAUNCHER_MAX_DEPTH) {
        bruce_launcher_menu_t *submenu =
            bruce_launcher__parse_json_object(arena, value, key, menu, depth + 1);
        if (submenu == NULL) return false;
        if (bruce_launcher__menu_add_submenu(menu, key, submenu)) return true;
        return false;
    }
    return true;
}

static bruce_launcher_menu_t *bruce_launcher__parse_json_object(
    bruce_launcher_menu_arena_t *arena, cJSON *root, const char *title, bruce_launcher_menu_t *parent,
    int depth
) {
    int capacity = bruce_launcher__json_entry_count(root, parent != NULL, depth);
    bruce_launcher_menu_t *menu = bruce_launcher__menu_create(arena, title, parent == NULL, capacity);
    if (menu == NULL) return NULL;

    cJSON *child;
    cJSON_ArrayForEach(child, root) {
        if (child->string != NULL &&
            !bruce_launcher__parse_json_value(arena, menu, child->string, child, depth))
            break;
    }
    if (parent != NULL) (void)bruce_launcher__menu_add_back(menu);
    return menu;
}

/* Builds the tree in a scratch internal-heap buffer (unchanged parsing logic
 * above), then copies the finished, self-relative-offset-only blob verbatim
 * into a memory__external_malloc() allocation (PSRAM, falling back to flash
 * swap) and frees the scratch copy. This moves the tree's ~8KB out of the
 * small internal heap for as long as the launcher runs, which is effectively
 * the whole time the device is on. The tree is never mutated after this
 * point, so returning the read-only external pointer directly is safe. */
static bruce_launcher_menu_t *bruce_launcher__parse_json(cJSON *root) {
    size_t allocation_size = bruce_launcher__json_allocation_size(root, false, 0);
    if (allocation_size == 0) return NULL;

    void *scratch = memory__calloc(1, allocation_size);
    if (scratch == NULL) return NULL;
    bruce_launcher_menu_arena_t arena = {
        .next = (uint8_t *)scratch,
        .remaining = allocation_size,
    };
    bruce_launcher_menu_t *menu =
        bruce_launcher__parse_json_object(&arena, root, BRUCE_LAUNCHER_TITLE, NULL, 0);
    if (menu == NULL) {
        memory__free(scratch);
        return NULL;
    }

    const void *data = memory__external_malloc(allocation_size);
    if (data == NULL) {
        memory__free(scratch);
        return NULL;
    }
    bruce_result_t write_result = memory__external_memcpy(data, 0, scratch, allocation_size);
    memory__free(scratch);
    if (write_result != BRUCE_OK) {
        (void)memory__external_free(data);
        return NULL;
    }

    s_menu_data = data;
    return (bruce_launcher_menu_t *)data;
}

bruce_launcher_menu_t *bruce_launcher__menu_load(void) {
    char *text = bruce_launcher__read_file(BRUCE_LAUNCHER_CONFIG_PATH);
    if (text == NULL) {
        if (bruce_launcher__write_default_config()) {
            text = bruce_launcher__read_file(BRUCE_LAUNCHER_CONFIG_PATH);
        } else {
            (void)notification__push(
                "Storage unavailable: launcher config not saved", BRUCE_NOTIFICATION_DURATION_MAX_MS
            );
        }
    }

    cJSON *root = text != NULL ? cJSON_Parse(text) : NULL;
    memory__free(text);
    if (root != NULL && cJSON_IsObject(root)) {
        bruce_launcher_menu_t *menu = bruce_launcher__parse_json(root);
        cJSON_Delete(root);
        if (menu != NULL) return menu;
    } else if (root != NULL) {
        cJSON_Delete(root);
    }

    root = cJSON_Parse(BRUCE_LAUNCHER_DEFAULT_JSON);
    if (root == NULL || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    bruce_launcher_menu_t *menu = bruce_launcher__parse_json(root);
    cJSON_Delete(root);
    return menu;
}
