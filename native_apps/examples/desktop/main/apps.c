#include "desktop.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* Names and icons of running apps. A process only has a name: the file name
 * for an app from a file, whose manifest has the rest, or a built-in command,
 * whose icon is in the launcher's menu. */

static const char *const s_extensions[] = {".elf", ".wasm", ".js"};

static bool apps__ends_with(const char *text, const char *end) {
    size_t length = strlen(text), end_length = strlen(end);
    return length > end_length && strcmp(text + length - end_length, end) == 0;
}

static bool apps__is_file(const char *name) {
    for (size_t i = 0; i < sizeof(s_extensions) / sizeof(s_extensions[0]); ++i) {
        if (apps__ends_with(name, s_extensions[i])) return true;
    }
    return false;
}

/* "netradio_esp32s3.elf" is "Netradio". */
static void apps__tidy(char *name) {
    for (size_t i = 0; i < sizeof(s_extensions) / sizeof(s_extensions[0]); ++i) {
        if (apps__ends_with(name, s_extensions[i])) name[strlen(name) - strlen(s_extensions[i])] = '\0';
    }
    char *chip = strstr(name, "_esp32");
    if (chip != NULL && chip != name && strpbrk(chip + 1, "_ ") == NULL) *chip = '\0';
    name[0] = (char)toupper((unsigned char)name[0]);
    for (char *c = name; *c != '\0'; ++c) {
        if (*c == '_') *c = ' ';
    }
}

static bruce_app_inspection_t *apps__inspect(const char *file) {
    static const char *const directories[] = {"/apps", "/bin", "/scripts"};
    for (size_t i = 0; i < sizeof(directories) / sizeof(directories[0]); ++i) {
        char path[BRUCE_PROCESS_NAME_MAX + 16];
        bool exists = false;
        snprintf(path, sizeof(path), "%s/%s", directories[i], file);
        if (storage__exists(path, &exists) != BRUCE_OK || !exists) continue;
        if (apps__ends_with(file, ".js")) return manifest__inspect_javascript(path);
        if (apps__ends_with(file, ".wasm")) return manifest__inspect_wasm(path);
        return manifest__inspect_elf(path);
    }
    return NULL;
}

/* The command's first word behind its variables, as in "BG=1 wifi toggle". */
static void apps__program(const char *command, char *out, size_t size) {
    for (;;) {
        while (*command == ' ') command++;
        size_t length = strcspn(command, " ");
        if (memchr(command, '=', length) == NULL) {
            snprintf(out, size, "%.*s", (int)length, command);
            return;
        }
        command += length;
    }
}

/* Entries without an icon of their own count for the submenu's, but less. */
static void apps__load_menu(desktop_t *desktop, size_t depth, const char *menu_icon) {
    bruce_launcher_tree_entry_t *entries =
        memory__calloc(BRUCE_LAUNCHER_TREE_ENTRIES_MAX, sizeof(*entries));
    if (entries == NULL) return;
    size_t count = menu__load(desktop, depth, entries);
    for (size_t i = 0; i < count; ++i) {
        const bruce_launcher_tree_entry_t *entry = &entries[i];
        bool own = entry->icon_name[0] != '\0';
        const char *icon = own ? entry->icon_name : menu_icon;
        if (entry->is_submenu) {
            if (depth == BRUCE_LAUNCHER_TREE_MAX_DEPTH) continue;
            memcpy(desktop->path[depth], entry->label, sizeof(entry->label));
            apps__load_menu(desktop, depth + 1, icon);
            continue;
        }
        char program[DESKTOP_PROGRAM_MAX];
        apps__program(entry->command, program, sizeof(program));
        program_icon_t *known = NULL;
        for (size_t p = 0; p < desktop->program_count && known == NULL; ++p) {
            if (strcmp(desktop->programs[p].program, program) == 0) known = &desktop->programs[p];
        }
        if (icon[0] == '\0' || (known != NULL && (known->own || !own))) continue;
        if (known == NULL) {
            if (desktop->program_count == DESKTOP_MAX_PROGRAMS) continue;
            known = &desktop->programs[desktop->program_count++];
        }
        snprintf(known->program, sizeof(known->program), "%s", program);
        snprintf(known->icon, sizeof(known->icon), "%s", icon);
        known->own = own;
    }
    memory__free(entries);
}

void apps__load_icons(desktop_t *desktop) { apps__load_menu(desktop, 0, ""); }

void apps__describe(const desktop_t *desktop, const char *process_name, window_t *window) {
    snprintf(window->name, sizeof(window->name), "%s", process_name);
    const char *icon = "application";
    if (apps__is_file(process_name)) {
        icon = app_runner__icon_for_path(process_name);
        bruce_app_inspection_t *app = apps__inspect(process_name);
        if (app != NULL) {
            if (app->manifest.app_name[0] != '\0') {
                snprintf(window->name, sizeof(window->name), "%s", app->manifest.app_name);
            }
            snprintf(window->icon, sizeof(window->icon), "%s", app->manifest.app_icon_name);
            memory__free(app);
        }
    } else {
        for (size_t i = 0; i < desktop->program_count; ++i) {
            if (strcmp(desktop->programs[i].program, process_name) == 0) icon = desktop->programs[i].icon;
        }
    }
    if (window->icon[0] == '\0' && icon != NULL) snprintf(window->icon, sizeof(window->icon), "%s", icon);
    apps__tidy(window->name);
}
