#include "app_runner.h"

#include "core/app_runner/app_runner.h"
#include "core/process/process.h"
#include "core/storage/storage.h"

#include "core_sdk/app_runner.h"
#include "core_sdk/ext_mem_loader.h"
#include "core_sdk/filetype.h"
#include "core_sdk/permission.h"
#include "core_sdk/process.h"
#include "core_sdk/result.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sdkconfig.h"

/* Only a handful of tests ever call app_runner__register() at runtime (the
 * rest of the registry is the compile-time table app_runner__register_all()
 * points at directly -- see its comment below); this just needs headroom
 * over that handful, not a general-purpose ceiling. */
#define APP_RUNNER_MAX_DYNAMIC_APPS 32
#define APP_RUNNER_PATH_MAX 160
/* Same handful-of-callers headroom as APP_RUNNER_MAX_DYNAMIC_APPS above -
 * the built-in loaders (main.c) go through app_runner__register_loaders_all()
 * instead, see s_builtin_loaders below. */
#define APP_RUNNER_MAX_DYNAMIC_LOADERS 8
#define APP_RUNNER_LOADER_EXTENSION_MAX 16
#define APP_RUNNER_LOADER_PROGRAM_MAX 32

/* The registry is split in two so the ~90 built-in commands
 * (app_runner__register_defaults() in main.c) cost nothing but a pointer and
 * a count instead of a copy: s_builtin_apps just aliases the caller's own
 * `static const` table (app_runner__register_all()), which the compiler
 * places in flash (.rodata), never RAM. Only genuinely runtime registration
 * -- selftest's dummy commands, today the only caller of the single-entry
 * app_runner__register() -- pays for the small mutable s_dynamic_apps array.
 * app_runner__at() is every reader's one seam between the two: callers walk
 * [0, app_runner__total_count()) and never know which half an index lands in. */
static const bruce_app_descriptor_t *s_builtin_apps;
static size_t s_builtin_count;
static bruce_app_descriptor_t s_dynamic_apps[APP_RUNNER_MAX_DYNAMIC_APPS];
static int s_dynamic_count;

static size_t app_runner__total_count(void) { return s_builtin_count + (size_t)s_dynamic_count; }

static const bruce_app_descriptor_t *app_runner__at(size_t index) {
    if (index < s_builtin_count) return &s_builtin_apps[index];
    index -= s_builtin_count;
    return index < (size_t)s_dynamic_count ? &s_dynamic_apps[index] : NULL;
}

/* Same builtin/dynamic split as the app registry above, but for a different
 * reason: app_runner__register_loader()'s contract never required the
 * caller's strings to outlive the call (they're copied into a fixed-size
 * buffer here) - a real third-party runtime loader is exactly what
 * s_dynamic_loaders exists for (see loader/registry's selftest case). The
 * ~10 built-in extensions (main.c) still cost nothing but a pointer and a
 * count, same as s_builtin_apps: app_runner__register_loaders_all() points
 * s_builtin_loaders straight at the caller's `static const` table instead of
 * copying it in. */
typedef struct {
    char extension[APP_RUNNER_LOADER_EXTENSION_MAX];
    char program[APP_RUNNER_LOADER_PROGRAM_MAX];
} app_runner_dynamic_loader_t;

static const bruce_loader_descriptor_t *s_builtin_loaders;
static size_t s_builtin_loader_count;
static app_runner_dynamic_loader_t s_dynamic_loaders[APP_RUNNER_MAX_DYNAMIC_LOADERS];
static int s_dynamic_loader_count;

static size_t app_runner__total_loader_count(void) { return s_builtin_loader_count + (size_t)s_dynamic_loader_count; }

/* Returns {NULL, NULL} past the end, same "walk [0, total_count)" contract
 * as app_runner__at(). Safe to use past its call site: extension/program
 * always point into either s_builtin_loaders' caller-owned static table or
 * s_dynamic_loaders' own storage, never a temporary. */
static bruce_loader_descriptor_t app_runner__loader_at(size_t index) {
    if (index < s_builtin_loader_count) return s_builtin_loaders[index];
    index -= s_builtin_loader_count;
    if (index < (size_t)s_dynamic_loader_count) {
        return (bruce_loader_descriptor_t){
            .extension = s_dynamic_loaders[index].extension,
            .program = s_dynamic_loaders[index].program,
        };
    }
    return (bruce_loader_descriptor_t){0};
}

static bool app_runner__path_has_extension(const char *path, const char *extension);

/* Extension-table lookup only (no I/O, no magic-byte/shebang fallback) -
 * the fast, common-case path for a recognized extension. See filetype.h's
 * detection-order notes for why the shebang fallback below needs the
 * heavier filetype__identify() instead. */
static bool app_runner__config_program_for_extension(const char *path, char *program_out, size_t program_out_size) {
    bruce_filetype_info_t info;
    if (filetype__lookup_extension(path, &info) != BRUCE_OK || info.program[0] == '\0') return false;
    if (strlen(info.program) >= program_out_size) return false;
    strncpy(program_out, info.program, program_out_size - 1);
    program_out[program_out_size - 1] = '\0';
    return true;
}

const char *app_runner__icon_for_path(const char *path) { return filetype__icon_for_path(path); }

static bool app_runner__mode_valid(bruce_launch_mode_t mode) {
    return mode == BRUCE_LAUNCH_FOREGROUND || mode == BRUCE_LAUNCH_BACKGROUND;
}

static bool app_runner__environment_requests_overlay(
    const bruce_environment_variable_t *environment, size_t environment_count
) {
    bool requested = false;
    for (size_t i = 0; i < environment_count; ++i) {
        if (environment[i].name != NULL && strcmp(environment[i].name, "OVERLAY") == 0) {
            requested = environment[i].value != NULL && strcmp(environment[i].value, "1") == 0;
        }
    }
    return requested;
}

bruce_result_t app_runner__register(
    const char *name, const char *description, const char *category, bruce_app_entry_t entry,
    uint32_t stack_bytes
) {
    if (name == NULL || name[0] == '\0' || description == NULL || description[0] == '\0' || entry == NULL) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }

    size_t total = app_runner__total_count();
    for (size_t i = 0; i < total; ++i) {
        if (strcmp(app_runner__at(i)->name, name) == 0) { return BRUCE_ERR_ALREADY_EXISTS; }
    }

    if (s_dynamic_count >= APP_RUNNER_MAX_DYNAMIC_APPS) { return BRUCE_ERR_RESOURCE_LIMIT; }

    s_dynamic_apps[s_dynamic_count] = (bruce_app_descriptor_t){
        .name = name,
        .description = description,
        .category = category,
        .entry = entry,
        .stack_bytes = stack_bytes,
    };
    s_dynamic_count++;
    return BRUCE_OK;
}

/* Registers the whole built-in command table in one call: see the
 * s_builtin_apps comment above for why this -- not N calls to
 * app_runner__register() -- is what keeps the table out of RAM. `apps` must
 * be a `static const` array (or otherwise outlive the system, same
 * requirement as app_runner__register()'s arguments); it is referenced in
 * place, never copied. Every entry is validated up front, exactly as
 * app_runner__register() would validate it one at a time, so a malformed or
 * duplicate entry is rejected before any of the table is installed. */
bruce_result_t app_runner__register_all(const bruce_app_descriptor_t *apps, size_t count) {
    if (apps == NULL && count > 0) return BRUCE_ERR_INVALID_ARGUMENT;
    for (size_t i = 0; i < count; ++i) {
        if (apps[i].name == NULL || apps[i].name[0] == '\0' || apps[i].description == NULL ||
            apps[i].description[0] == '\0' || apps[i].entry == NULL) {
            return BRUCE_ERR_INVALID_ARGUMENT;
        }
        for (size_t j = 0; j < i; ++j) {
            if (strcmp(apps[j].name, apps[i].name) == 0) return BRUCE_ERR_ALREADY_EXISTS;
        }
    }
    s_builtin_apps = apps;
    s_builtin_count = count;
    return BRUCE_OK;
}

size_t app_runner__command_count(void) { return app_runner__total_count(); }

const char *app_runner__command_name(size_t index) {
    const bruce_app_descriptor_t *app = app_runner__at(index);
    return app != NULL ? app->name : NULL;
}

const char *app_runner__command_description(size_t index) {
    const bruce_app_descriptor_t *app = app_runner__at(index);
    return app != NULL ? app->description : NULL;
}

const char *app_runner__command_category(size_t index) {
    const bruce_app_descriptor_t *app = app_runner__at(index);
    return app != NULL ? app->category : NULL;
}

static bruce_app_entry_t app_runner__find_builtin(const char *app_name) {
    size_t total = app_runner__total_count();
    for (size_t i = 0; i < total; ++i) {
        const bruce_app_descriptor_t *app = app_runner__at(i);
        if (strcmp(app->name, app_name) == 0) { return app->entry; }
    }
    return NULL;
}

bruce_result_t app_runner__register_loader(const char *extension, const char *program) {
    if (extension == NULL || extension[0] != '.' || extension[1] == '\0' || program == NULL ||
        program[0] == '\0' || strlen(extension) >= APP_RUNNER_LOADER_EXTENSION_MAX ||
        strlen(program) >= APP_RUNNER_LOADER_PROGRAM_MAX) {
        return BRUCE_ERR_INVALID_ARGUMENT;
    }

    size_t total = app_runner__total_loader_count();
    for (size_t i = 0; i < total; ++i) {
        if (strcmp(app_runner__loader_at(i).extension, extension) == 0) { return BRUCE_ERR_ALREADY_EXISTS; }
    }

    if (s_dynamic_loader_count >= APP_RUNNER_MAX_DYNAMIC_LOADERS) { return BRUCE_ERR_RESOURCE_LIMIT; }

    app_runner_dynamic_loader_t *loader = &s_dynamic_loaders[s_dynamic_loader_count++];
    strncpy(loader->extension, extension, APP_RUNNER_LOADER_EXTENSION_MAX - 1);
    loader->extension[APP_RUNNER_LOADER_EXTENSION_MAX - 1] = '\0';
    strncpy(loader->program, program, APP_RUNNER_LOADER_PROGRAM_MAX - 1);
    loader->program[APP_RUNNER_LOADER_PROGRAM_MAX - 1] = '\0';
    return BRUCE_OK;
}

/* Registers the whole built-in extension table in one call, the loader-table
 * counterpart to app_runner__register_all() (see s_builtin_loaders' comment
 * above). Unlike that one, this never copies: `loaders` is referenced in
 * place, so it must be `static const` (or otherwise outlive the system) -
 * this is a *tighter* requirement than app_runner__register_loader()'s own
 * (which copies), because the bulk path skips that copy for the RAM saving. */
bruce_result_t app_runner__register_loaders_all(const bruce_loader_descriptor_t *loaders, size_t count) {
    if (loaders == NULL && count > 0) return BRUCE_ERR_INVALID_ARGUMENT;
    for (size_t i = 0; i < count; ++i) {
        if (loaders[i].extension == NULL || loaders[i].extension[0] != '.' || loaders[i].extension[1] == '\0' ||
            loaders[i].program == NULL || loaders[i].program[0] == '\0') {
            return BRUCE_ERR_INVALID_ARGUMENT;
        }
        for (size_t j = 0; j < i; ++j) {
            if (strcmp(loaders[j].extension, loaders[i].extension) == 0) return BRUCE_ERR_ALREADY_EXISTS;
        }
    }
    s_builtin_loaders = loaders;
    s_builtin_loader_count = count;
    return BRUCE_OK;
}

static bool app_runner__path_is_valid(const char *path) {
    if (path == NULL || strstr(path, "..") != NULL) { return false; }
    return path[0] == '/' || strncmp(path, "./", 2) == 0;
}

static bool app_runner__normalize_path(const char *path, char *out, size_t out_size) {
    if (path == NULL || strstr(path, "..") != NULL || out_size == 0) { return false; }
    int len;
    if (path[0] == '/') {
        len = snprintf(out, out_size, "%s", path);
    } else if (strncmp(path, "./", 2) == 0) {
        len = snprintf(out, out_size, "/%s", path + 2);
    } else {
        return false;
    }
    return len > 0 && (size_t)len < out_size;
}

static bool app_runner__path_has_extension(const char *path, const char *extension) {
    size_t path_len = strlen(path);
    size_t ext_len = strlen(extension);
    return path_len > ext_len && strcasecmp(path + path_len - ext_len, extension) == 0;
}

/* Returns a {NULL, NULL} sentinel (never a real entry with a NULL program)
 * when no loader matches - callers test .program == NULL for "not found",
 * same as the pointer-return version this replaced. */
static bruce_loader_descriptor_t app_runner__find_loader_for_path(const char *path) {
    size_t total = app_runner__total_loader_count();
    for (size_t i = 0; i < total; ++i) {
        bruce_loader_descriptor_t loader = app_runner__loader_at(i);
        if (app_runner__path_has_extension(path, loader.extension)) { return loader; }
    }
    return (bruce_loader_descriptor_t){0};
}

static bool app_runner__append_quoted(char *out, size_t capacity, size_t *used, const char *value);

int app_runner__run_path_with_environment(
    const char *path, const char *arg, bruce_launch_mode_t mode,
    const bruce_environment_variable_t *environment, size_t environment_count
) {
    if (!app_runner__mode_valid(mode)) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!app_runner__path_is_valid(path)) { return BRUCE_ERR_INVALID_PATH; }

    bruce_result_t permission_result = permission__check(BRUCE_PERMISSION_EXECUTE);
    if (permission_result != BRUCE_OK) { return permission_result; }

    /* normalized_path/configured_program/loader_arg bundled into one
     * heap allocation (rather than three separate stack locals, ~600 bytes
     * combined) because this runs on whichever task launched the app --
     * typically "shell" (see shell_executor__launch_external(), which
     * already heap-allocates its own locals for the same reason), whose
     * stack budget is small and shared with everything else already on its
     * call stack down into process creation and ELF/manifest loading. A
     * stack overflow launching an ELF straight from the shell (as opposed
     * to the GUI launcher, whose task has more headroom) was traced to
     * exactly this kind of accumulated per-frame cost. */
    struct {
        char normalized_path[APP_RUNNER_PATH_MAX];
        char configured_program[APP_RUNNER_LOADER_PROGRAM_MAX];
        char loader_arg[APP_RUNNER_PATH_MAX * 2 + 2 + 256];
    } *scratch = malloc(sizeof(*scratch));
    if (scratch == NULL) return BRUCE_ERR_NO_MEMORY;

    if (!app_runner__normalize_path(path, scratch->normalized_path, sizeof(scratch->normalized_path))) {
        free(scratch);
        return BRUCE_ERR_INVALID_PATH;
    }

    bruce_loader_descriptor_t loader = app_runner__find_loader_for_path(scratch->normalized_path);
    const char *program = loader.program;
    if (app_runner__config_program_for_extension(
            scratch->normalized_path, scratch->configured_program, sizeof(scratch->configured_program)
        )) {
        program = scratch->configured_program;
    }
    if (program == NULL) {
        /* Neither a built-in loader nor extensions.conf claimed this
         * extension (or the path has none) - fall back to sniffing a
         * shebang line, e.g. an extensionless script or one whose
         * extension isn't configured. bruce_filetype_info_t (~350+ bytes,
         * mostly fixed-size description/mimetype/icon/action buffers this
         * call never looks at) is heap-allocated too, and only in this
         * already-uncommon branch, rather than paid for on every call. */
        bruce_filetype_info_t *info = malloc(sizeof(*info));
        if (info != NULL) {
            if (filetype__identify(scratch->normalized_path, info) == BRUCE_OK && !info->is_directory &&
                info->program[0] != '\0' && strlen(info->program) < sizeof(scratch->configured_program)) {
                strncpy(scratch->configured_program, info->program, sizeof(scratch->configured_program) - 1);
                scratch->configured_program[sizeof(scratch->configured_program) - 1] = '\0';
                program = scratch->configured_program;
            }
            free(info);
        }
    }
    if (program == NULL) {
        // printf("app_runner__run_path: normalized_path=%s, loader=NULL\n", scratch->normalized_path);
        free(scratch);
        return BRUCE_ERR_NOT_FOUND;
    }
    size_t used = 0;
    if (!app_runner__append_quoted(scratch->loader_arg, sizeof(scratch->loader_arg), &used,
                                   scratch->normalized_path)) {
        free(scratch);
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (arg != NULL && arg[0] != '\0') {
        int written = snprintf(scratch->loader_arg + used, sizeof(scratch->loader_arg) - used, " %s", arg);
        if (written < 0 || (size_t)written >= sizeof(scratch->loader_arg) - used) {
            free(scratch);
            return BRUCE_ERR_INVALID_ARGUMENT;
        }
    }
    /* scratch is heap, not stack, so holding it open across this call costs
     * nothing on this frame -- no need to copy program/loader_arg out of it
     * first, just free it after. */
    int result = app_runner__run_with_environment(program, scratch->loader_arg, mode, environment, environment_count);
    free(scratch);
    return result;
}

int app_runner__run_path(const char *path, const char *arg, bruce_launch_mode_t mode) {
    return app_runner__run_path_with_environment(path, arg, mode, NULL, 0);
}

int app_runner__spawn_loader_process(
    const char *permission_key, bool gui_requested, bruce_launch_mode_t mode, uint32_t stack_size,
    const bruce_environment_variable_t *environment, size_t environment_count,
    bruce_loader_process_entry_fn entry, void *context
) {
    return app_runner__spawn_loader_process_owned(
        permission_key, gui_requested, mode, stack_size, environment, environment_count, entry, context, NULL
    );
}

int app_runner__spawn_loader_process_owned(
    const char *permission_key, bool gui_requested, bruce_launch_mode_t mode, uint32_t stack_size,
    const bruce_environment_variable_t *environment, size_t environment_count,
    bruce_loader_process_entry_fn entry, void *context, bruce_loader_process_cleanup_fn cleanup
) {
    return app_runner__spawn_loader_process_owned_with_stop(
        permission_key,
        gui_requested,
        mode,
        stack_size,
        environment,
        environment_count,
        entry,
        context,
        cleanup,
        NULL
    );
}

int app_runner__spawn_loader_process_owned_with_stop(
    const char *permission_key, bool gui_requested, bruce_launch_mode_t mode, uint32_t stack_size,
    const bruce_environment_variable_t *environment, size_t environment_count,
    bruce_loader_process_entry_fn entry, void *context, bruce_loader_process_cleanup_fn cleanup,
    bruce_loader_process_stop_fn stop
) {
    if (entry == NULL || !app_runner__mode_valid(mode)) { return BRUCE_ERR_INVALID_ARGUMENT; }
    process_create_params_t params = {
        .name = (permission_key != NULL && permission_key[0] != '\0') ? permission_key : "app",
        .entry = NULL,
        .argc = 0,
        .argv = NULL,
        .built_in = false,
        .gui_requested = gui_requested,
        .permission_key = permission_key,
        .start_in_background = mode == BRUCE_LAUNCH_BACKGROUND,
        .preserve_display = app_runner__environment_requests_overlay(environment, environment_count),
        .environment = environment,
        .environment_count = environment_count,
        .stack_bytes = stack_size,
        .process_entry = entry,
        .process_entry_context = context,
        .process_entry_cleanup = cleanup,
        .process_entry_stop = stop,
    };
    bruce_process_id_t process_id = BRUCE_PROCESS_ID_INVALID;
    bruce_result_t create_result = process_registry__create(&params, &process_id);
    return create_result == BRUCE_OK ? (int)process_id : (int)create_result;
}

void app_runner__free_args(char **argv, int argc) {
    if (argv == NULL) { return; }
    for (int i = 0; i < argc; ++i) { free(argv[i]); }
    free(argv);
}

bruce_result_t app_runner__parse_args(const char *arg, char ***out_argv, int *out_argc) {
    *out_argv = NULL;
    *out_argc = 0;
    if (arg == NULL || arg[0] == '\0') { return BRUCE_OK; }

    size_t length = strlen(arg);
    char *token = malloc(length + 1);
    if (token == NULL) { return BRUCE_ERR_NO_MEMORY; }

    char **argv = NULL;
    int argc = 0;
    size_t i = 0;

    while (i < length) {
        while (i < length && (arg[i] == ' ' || arg[i] == '\t')) { i++; }
        if (i >= length) { break; }

        size_t token_len = 0;
        bool in_single = false;
        bool in_double = false;

        while (i < length) {
            char c = arg[i];
            if (in_single) {
                if (c == '\'') {
                    in_single = false;
                    i++;
                    continue;
                }
                token[token_len++] = c;
                i++;
                continue;
            }
            if (in_double) {
                if (c == '"') {
                    in_double = false;
                    i++;
                    continue;
                }
                if (c == '\\' && i + 1 < length && (arg[i + 1] == '"' || arg[i + 1] == '\\')) {
                    token[token_len++] = arg[i + 1];
                    i += 2;
                    continue;
                }
                token[token_len++] = c;
                i++;
                continue;
            }
            if (c == ' ' || c == '\t') { break; }
            if (c == '\'') {
                in_single = true;
                i++;
                continue;
            }
            if (c == '"') {
                in_double = true;
                i++;
                continue;
            }
            if (c == '\\') {
                if (i + 1 >= length) {
                    free(token);
                    app_runner__free_args(argv, argc);
                    return BRUCE_ERR_INVALID_ARGUMENT;
                }
                token[token_len++] = arg[i + 1];
                i += 2;
                continue;
            }
            token[token_len++] = c;
            i++;
        }

        if (in_single || in_double) {
            free(token);
            app_runner__free_args(argv, argc);
            return BRUCE_ERR_INVALID_ARGUMENT;
        }

        token[token_len] = '\0';
        char **grown = realloc(argv, sizeof(char *) * (size_t)(argc + 1));
        if (grown == NULL) {
            free(token);
            app_runner__free_args(argv, argc);
            return BRUCE_ERR_NO_MEMORY;
        }
        argv = grown;
        argv[argc] = malloc(token_len + 1);
        if (argv[argc] == NULL) {
            free(token);
            app_runner__free_args(argv, argc);
            return BRUCE_ERR_NO_MEMORY;
        }
        memcpy(argv[argc], token, token_len + 1);
        argc++;
    }

    free(token);
    *out_argv = argv;
    *out_argc = argc;
    return BRUCE_OK;
}

/* AppRunner records this process context ahead of any launch-time permission
 * check (see migration_plan.md, "Dialog and process interaction"). */
bool app_runner__environment_requests_gui(
    const bruce_environment_variable_t *environment, size_t environment_count
) {
    bool requested = false;
    for (size_t i = 0; i < environment_count; ++i) {
        if (environment[i].name != NULL && strcmp(environment[i].name, "GUI") == 0) {
            requested = environment[i].value != NULL && strcmp(environment[i].value, "1") == 0;
        }
    }
    return requested;
}

int app_runner__run_with_environment(
    const char *app_name, const char *arg, bruce_launch_mode_t mode,
    const bruce_environment_variable_t *environment, size_t environment_count
) {
    if (!app_runner__mode_valid(mode)) return BRUCE_ERR_INVALID_ARGUMENT;
    if (app_name == NULL || app_name[0] == '\0') { return BRUCE_ERR_INVALID_ARGUMENT; }

    bruce_result_t permission_result = permission__check(BRUCE_PERMISSION_EXECUTE);
    if (permission_result != BRUCE_OK) { return permission_result; }

    char **argv = NULL;
    int argc = 0;
    bruce_result_t parse_result = app_runner__parse_args(arg, &argv, &argc);
    if (parse_result != BRUCE_OK) { return parse_result; }

    /* 1. registered built-in. */
    bruce_app_entry_t entry = app_runner__find_builtin(app_name);
    // printf("app_runner__run: app_name=%s, entry=%p\n", app_name, (void *)entry);
    // fflush(stdout);
    int result;
    if (entry != NULL) {
        char *command_name = malloc(strlen(app_name) + 1u);
        if (command_name == NULL) {
            app_runner__free_args(argv, argc);
            return BRUCE_ERR_NO_MEMORY;
        }
        strcpy(command_name, app_name);
        char **full_argv = realloc(argv, ((size_t)argc + 1u) * sizeof(*full_argv));
        if (full_argv == NULL) {
            free(command_name);
            app_runner__free_args(argv, argc);
            return BRUCE_ERR_NO_MEMORY;
        }
        argv = full_argv;
        memmove(argv + 1, argv, (size_t)argc * sizeof(*argv));
        argv[0] = command_name;
        argc++;

        process_create_params_t params = {
            .name = app_name,
            .entry = entry,
            .argc = argc,
            .argv = argv,
            .built_in = true,
            .gui_requested = app_runner__environment_requests_gui(environment, environment_count),
            .start_in_background = mode == BRUCE_LAUNCH_BACKGROUND,
            .preserve_display = app_runner__environment_requests_overlay(environment, environment_count),
            .environment = environment,
            .environment_count = environment_count,
            .stack_bytes = 0,
        };
        size_t total = app_runner__total_count();
        for (size_t i = 0; i < total; ++i) {
            const bruce_app_descriptor_t *app = app_runner__at(i);
            if (app->entry == entry) {
                params.stack_bytes = app->stack_bytes;
                params.single_instance = app->single_instance;
                break;
            }
        }
        bruce_process_id_t process_id = BRUCE_PROCESS_ID_INVALID;
        bruce_result_t create_result = process_registry__create(&params, &process_id);
        result = create_result == BRUCE_OK ? (int)process_id : (int)create_result;
    } else {
        /* 2. every registered loader, in registration order, matching
         * /bin/<app_name><extension> or, failing that, /apps/; in each,
         * a build for this chip (<app_name>_esp32s3.elf) also matches. */
        result = BRUCE_ERR_NOT_FOUND;
        /* Heap, not stack, for the same reason app_runner__run_path_with_
         * environment() heap-allocates its own equivalents: this runs on
         * whatever task launched the app (often "shell", a tight stack
         * budget shared with everything else down into process creation
         * and ELF/manifest loading), and loader_arg alone is ~400 bytes. */
        struct {
            char path[APP_RUNNER_PATH_MAX];
            char loader_arg[APP_RUNNER_PATH_MAX + 1 + 256];
        } *scratch = malloc(sizeof(*scratch));
        if (scratch == NULL) {
            result = BRUCE_ERR_NO_MEMORY;
        } else {
            size_t total_loaders = app_runner__total_loader_count();
            for (size_t i = 0; i < total_loaders; ++i) {
                bruce_loader_descriptor_t loader = app_runner__loader_at(i);
                bool found = false;
                static const char *const search_dirs[] = {"/bin", "/apps"};
                static const char *const suffixes[] = {"", "_" CONFIG_IDF_TARGET};
                for (size_t n = 0; n < 4 && !found; ++n) {
                    int written = snprintf(
                        scratch->path,
                        sizeof(scratch->path),
                        "%s/%s%s%s",
                        search_dirs[n / 2],
                        app_name,
                        suffixes[n % 2],
                        loader.extension
                    );
                    found = written >= 0 && (size_t)written < sizeof(scratch->path) &&
                            storage__exists_internal(scratch->path);
                }
                if (found) {
                    int written_arg = snprintf(
                        scratch->loader_arg,
                        sizeof(scratch->loader_arg),
                        "\"%s\"%s%s",
                        scratch->path,
                        arg != NULL && arg[0] != '\0' ? " " : "",
                        arg != NULL ? arg : ""
                    );
                    if (written_arg < 0 || (size_t)written_arg >= sizeof(scratch->loader_arg)) {
                        result = BRUCE_ERR_INVALID_ARGUMENT;
                    } else {
                        result = app_runner__run_with_environment(
                            loader.program, scratch->loader_arg, mode, environment, environment_count
                        );
                    }
                    break;
                }
            }
            free(scratch);
        }
    }

    app_runner__free_args(argv, argc);
    return result;
}

int app_runner__run(const char *app_name, const char *arg, bruce_launch_mode_t mode) {
    return app_runner__run_with_environment(app_name, arg, mode, NULL, 0);
}

static bool app_runner__environment_name_valid(const char *name) {
    if (name == NULL || name[0] == '\0' || !(isalpha((unsigned char)name[0]) || name[0] == '_')) return false;
    for (size_t i = 1; name[i] != '\0'; ++i) {
        if (!(isalnum((unsigned char)name[i]) || name[i] == '_')) return false;
    }
    return strlen(name) < BRUCE_ENVIRONMENT_NAME_MAX;
}

static bool app_runner__append_quoted(char *out, size_t capacity, size_t *used, const char *value) {
    size_t needed = *used > 0 ? 1u : 0u;
    needed += 2u;
    for (const char *p = value; *p != '\0'; ++p) needed += (*p == '\\' || *p == '"') ? 2u : 1u;
    if (*used + needed >= capacity) return false;
    if (*used > 0) out[(*used)++] = ' ';
    out[(*used)++] = '"';
    for (const char *p = value; *p != '\0'; ++p) {
        if (*p == '\\' || *p == '"') out[(*used)++] = '\\';
        out[(*used)++] = *p;
    }
    out[(*used)++] = '"';
    out[*used] = '\0';
    return true;
}

static bool app_runner__is_shell_operator(const char *word) {
    return strcmp(word, "&&") == 0 || strcmp(word, "||") == 0 || strcmp(word, ";") == 0 ||
           strcmp(word, "|") == 0;
}

/* "a && b" as `shell -c "a && b"`: words stay quoted, operators don't. */
static bool app_runner__shell_script(char *out, size_t capacity, char **words, int first, int count) {
    size_t used = 0;
    out[0] = '\0';
    for (int i = first; i < count; ++i) {
        if (!app_runner__is_shell_operator(words[i])) {
            if (!app_runner__append_quoted(out, capacity, &used, words[i])) return false;
            continue;
        }
        int written = snprintf(out + used, capacity - used, " %s", words[i]);
        if (written < 0 || (size_t)written >= capacity - used) return false;
        used += (size_t)written;
    }
    return true;
}

bruce_result_t app_runner__run_command(const char *command_line, bruce_launch_mode_t default_mode) {
    if (command_line == NULL || !app_runner__mode_valid(default_mode)) return BRUCE_ERR_INVALID_ARGUMENT;
    char **words = NULL;
    int word_count = 0;
    bruce_result_t parsed = app_runner__parse_args(command_line, &words, &word_count);
    if (parsed != BRUCE_OK) return parsed;
    if (word_count == 0) {
        app_runner__free_args(words, word_count);
        return BRUCE_ERR_INVALID_ARGUMENT;
    }

    bruce_environment_variable_t environment[BRUCE_ENVIRONMENT_MAX_VARIABLES];
    size_t environment_count = 0;
    int command_index = 0;
    bruce_launch_mode_t mode = default_mode;
    while (command_index < word_count) {
        const char *word = words[command_index];
        if (word[0] == '/' || strncmp(word, "./", 2) == 0) break;
        char *equals = strchr(words[command_index], '=');
        if (equals == NULL) break;
        *equals = '\0';
        const char *name = words[command_index];
        const char *value = equals + 1;
        if (!app_runner__environment_name_valid(name) || strlen(value) >= BRUCE_ENVIRONMENT_VALUE_MAX ||
            environment_count >= BRUCE_ENVIRONMENT_MAX_VARIABLES) {
            app_runner__free_args(words, word_count);
            return BRUCE_ERR_INVALID_ARGUMENT;
        }
        if (strcmp(name, "BG") == 0) {
            if (strcmp(value, "0") == 0) mode = BRUCE_LAUNCH_FOREGROUND;
            else if (strcmp(value, "1") == 0) mode = BRUCE_LAUNCH_BACKGROUND;
            else {
                app_runner__free_args(words, word_count);
                return BRUCE_ERR_INVALID_ARGUMENT;
            }
        }
        environment[environment_count++] = (bruce_environment_variable_t){.name = name, .value = value};
        command_index++;
    }
    if (command_index >= word_count) {
        app_runner__free_args(words, word_count);
        return BRUCE_ERR_INVALID_ARGUMENT;
    }

    bool chained = false;
    for (int i = command_index + 1; i < word_count; ++i) {
        chained = chained || app_runner__is_shell_operator(words[i]);
    }

    /* A chain is quoted twice: once into the script, then as shell's -c argument. */
    size_t argument_capacity = strlen(command_line) * 4u + 16u;
    char *arguments = malloc(argument_capacity);
    char *script = chained ? malloc(argument_capacity) : NULL;
    if (arguments == NULL || (chained && script == NULL)) {
        free(arguments);
        free(script);
        app_runner__free_args(words, word_count);
        return BRUCE_ERR_NO_MEMORY;
    }
    arguments[0] = '\0';
    size_t used = 0;
    bool fits = true;
    if (chained) {
        fits = app_runner__shell_script(script, argument_capacity, words, command_index, word_count) &&
               app_runner__append_quoted(arguments, argument_capacity, &used, "-c") &&
               app_runner__append_quoted(arguments, argument_capacity, &used, script);
    }
    for (int i = command_index + 1; fits && !chained && i < word_count; ++i) {
        fits = app_runner__append_quoted(arguments, argument_capacity, &used, words[i]);
    }
    free(script);
    if (!fits) {
        free(arguments);
        app_runner__free_args(words, word_count);
        return BRUCE_ERR_RESOURCE_LIMIT;
    }
    const char *command = chained ? "shell" : words[command_index];
    int result;
    if (command[0] == '/' || strncmp(command, "./", 2) == 0) {
        result = app_runner__run_path_with_environment(
            command, used > 0 ? arguments : NULL, mode, environment, environment_count
        );
    } else {
        result = app_runner__run_with_environment(
            command, used > 0 ? arguments : NULL, mode, environment, environment_count
        );
    }
    free(arguments);
    app_runner__free_args(words, word_count);
    return result;
}
