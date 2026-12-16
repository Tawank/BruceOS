#include "shell_builtins.h"

#include <ctype.h>
#include <errno.h> // IWYU pragma: export
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/memory.h"
#include "core_sdk/environment.h"
#include "core_sdk/input.h"
#include "core_sdk/stdio.h"
#include "core_sdk/app_runner.h"
#include "core_sdk/storage.h"
#include "core_sdk/tty.h"
#include "shell_arith.h"
#include "shell_array.h"
#include "shell_compound.h"
#include "shell_condition.h"
#include "shell_parser.h"
#include "shell_executor.h"
#include "shell_jobs.h"

/* Name + one-line description, kept side by side so a new builtin can't add
 * one without the other -- shell_builtins__description() backs both `man`'s
 * "Shell Built-ins" listing and its --gen-md section (see man_app.c). */
typedef struct {
    const char *name;
    const char *description;
} shell_builtin_entry_t;

static const shell_builtin_entry_t s_shell_builtins[] = {
    {"echo", "Print arguments"},
    {"printf", "Print formatted output"},
    {"true", "Return success"},
    {"emit", "Press keys for the app in front: emit UP, emit SELECT"},
    {"false", "Return failure"},
    {"cd", "Change the working directory"},
    {"set", "List shell variables"},
    {"unset", "Remove a variable"},
    {"export", "Mark a variable for export to child processes"},
    {"clear", "Erase the screen"},
    {"reset", "Reset the terminal"},
    {"help", "List shell built-ins and usage"},
    {"exit", "Exit the shell"},
    {"test", "Evaluate a conditional expression"},
    {"[", "Evaluate a conditional expression"},
    {"[[", "Evaluate a conditional expression"},
    {"break", "Break out of a for/while loop"},
    {"continue", "Skip to the next iteration of a for/while loop"},
    {"return", "Return from a shell function"},
    {"shift", "Shift positional parameters left"},
    {"read", "Read a line into a variable"},
    {"getopts", "Parse positional-parameter options one at a time"},
    {"time", "Time how long a command takes"},
    {"local", "Declare a function-local variable"},
    {"jobs", "List background jobs"},
    {"wait", "Wait for a background job to finish"},
    {"kill", "Send a signal to a job or process"},
    {"fg", "Bring a background job to the foreground"},
    {"bg", "Resume a paused job in the background"},
    {"disown", "Stop tracking a job without touching it"},
    {"trap", "Run a command when a signal is received or the shell exits"},
    {"tput", "Query terminal capabilities (cols/lines)"},
    {"command", "Check whether a command exists (-v/-V)"},
};

static int shell_builtins__find_index(const shell_state_t *state, const char *name) {
    for (size_t i = 0; i < state->variable_count; ++i) {
        if (strcmp(state->variables[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static char *shell_builtins__dup(const char *text, size_t length) {
    char *copy = memory__malloc(length + 1);
    if (copy == NULL) return NULL;
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

static void shell_builtins__remove_at(shell_state_t *state, size_t index) {
    memory__free(state->variables[index].name);
    memory__free(state->variables[index].value);
    size_t last = state->variable_count - 1;
    if (index != last) state->variables[index] = state->variables[last];
    state->variable_count--;
}

const char *shell_builtins__get(const shell_state_t *state, const char *name) {
    int index = shell_builtins__find_index(state, name);
    return index >= 0 ? state->variables[index].value : NULL;
}

int shell_builtins__set(shell_state_t *state, const char *name, const char *value) {
    size_t name_length = strlen(name);
    size_t value_length = strlen(value);
    if (!shell_parser__valid_name(name, name_length) || name_length >= SHELL__VARIABLE_NAME_MAX ||
        value_length >= SHELL__VARIABLE_VALUE_MAX) {
        stdio__printf("shell: invalid or oversized variable assignment\n");
        return 2;
    }
    char *value_copy = shell_builtins__dup(value, value_length);
    if (value_copy == NULL) {
        stdio__printf("shell: out of memory\n");
        return 1;
    }
    int index = shell_builtins__find_index(state, name);
    if (index >= 0) {
        if (state->variables[index].exported && environment__set(name, value) != BRUCE_OK) {
            memory__free(value_copy);
            return 1;
        }
        memory__free(state->variables[index].value);
        state->variables[index].value = value_copy;
        return 0;
    }
    if (state->variable_count >= SHELL__MAX_VARIABLES) {
        stdio__printf("shell: variable limit reached\n");
        memory__free(value_copy);
        return 1;
    }
    if (state->variable_count >= state->variable_capacity) {
        size_t new_capacity = state->variable_capacity == 0 ? 4 : state->variable_capacity * 2;
        if (new_capacity > SHELL__MAX_VARIABLES) new_capacity = SHELL__MAX_VARIABLES;
        shell_variable_t *grown = memory__realloc(state->variables, new_capacity * sizeof(*grown));
        if (grown == NULL) {
            stdio__printf("shell: out of memory\n");
            memory__free(value_copy);
            return 1;
        }
        state->variables = grown;
        state->variable_capacity = new_capacity;
    }
    char *name_copy = shell_builtins__dup(name, name_length);
    if (name_copy == NULL) {
        stdio__printf("shell: out of memory\n");
        memory__free(value_copy);
        return 1;
    }
    state->variables[state->variable_count].name = name_copy;
    state->variables[state->variable_count].value = value_copy;
    state->variables[state->variable_count].exported = false;
    state->variable_count++;
    return 0;
}

void shell_builtins__unset(shell_state_t *state, const char *name) {
    int index = shell_builtins__find_index(state, name);
    if (index >= 0) shell_builtins__remove_at(state, (size_t)index);
    (void)environment__unset(name);
}

int shell_builtins__export(shell_state_t *state, const char *name) {
    int index = shell_builtins__find_index(state, name);
    if (index < 0) {
        int status = shell_builtins__set(state, name, "");
        if (status != 0) return status;
        index = shell_builtins__find_index(state, name);
    }
    bruce_result_t result = environment__set(name, state->variables[index].value);
    if (result != BRUCE_OK) {
        stdio__printf("shell: could not export %s (%d)\n", name, result);
        return 1;
    }
    state->variables[index].exported = true;
    return 0;
}

static int shell_builtins__assignment(shell_state_t *state, const char *assignment) {
    const char *equals = strchr(assignment, '=');
    if (equals == NULL) return 2;
    size_t name_length = (size_t)(equals - assignment);
    if (name_length >= SHELL__VARIABLE_NAME_MAX || !shell_parser__valid_name(assignment, name_length)) {
        stdio__printf("shell: invalid variable name\n");
        return 2;
    }
    char name[SHELL__VARIABLE_NAME_MAX];
    memcpy(name, assignment, name_length);
    name[name_length] = '\0';
    return shell_builtins__set(state, name, equals + 1);
}

bool shell_builtins__resolve_path(const shell_state_t *state, const char *path, char *out_path) {
    char combined[BRUCE_STORAGE_PATH_MAX * 2];
    const char *working_directory = shell_builtins__get(state, "PWD");
    if (working_directory == NULL || working_directory[0] != '/') working_directory = "/";
    if (path == NULL || path[0] == '\0') path = working_directory;
    int written = path[0] == '/' ? snprintf(combined, sizeof(combined), "%s", path)
                                 : snprintf(
                                       combined,
                                       sizeof(combined),
                                       "%s%s%s",
                                       working_directory,
                                       strcmp(working_directory, "/") == 0 ? "" : "/",
                                       path
                                   );
    if (written < 0 || (size_t)written >= sizeof(combined)) return false;

    size_t out_length = 1;
    out_path[0] = '/';
    out_path[1] = '\0';
    const char *cursor = combined;
    while (*cursor != '\0') {
        while (*cursor == '/') cursor++;
        const char *component = cursor;
        while (*cursor != '\0' && *cursor != '/') cursor++;
        size_t length = (size_t)(cursor - component);
        if (length == 0 || (length == 1 && component[0] == '.')) continue;
        if (length == 2 && component[0] == '.' && component[1] == '.') {
            while (out_length > 1 && out_path[out_length - 1] != '/') out_length--;
            if (out_length > 1) out_length--;
            out_path[out_length] = '\0';
            continue;
        }
        size_t separator = out_length > 1 ? 1u : 0u;
        if (out_length + separator + length >= BRUCE_STORAGE_PATH_MAX) return false;
        if (separator != 0) out_path[out_length++] = '/';
        memcpy(out_path + out_length, component, length);
        out_length += length;
        out_path[out_length] = '\0';
    }
    return true;
}

static int shell_builtins__cd(shell_state_t *state, int argc, char **argv) {
    if (argc > 2) {
        stdio__printf("shell: cd: too many arguments\n");
        return 2;
    }
    char path[BRUCE_STORAGE_PATH_MAX];
    if (!shell_builtins__resolve_path(state, argc == 2 ? argv[1] : "/", path)) {
        stdio__printf("cd: invalid path\n");
        return 1;
    }
    size_t count = 0;
    bruce_result_t result = storage__list(path, NULL, 0, &count);
    if (result != BRUCE_OK) {
        stdio__printf("cd: %s: error %d\n", path, result);
        return 1;
    }
    int status = shell_builtins__set(state, "PWD", path);
    return status == 0 ? shell_builtins__export(state, "PWD") : status;
}

/* Default $IFS (space/tab/newline), used whenever the variable itself is
 * unset -- same fallback bash applies. An *explicitly* empty "IFS=" (as in
 * "IFS= read -r line", used throughout a script like xmas.ysap.sh to keep a
 * line's own leading/trailing whitespace -- its tree/sign/moon art is
 * meaningless without it) is a real, different value from "unset": it
 * disables field-splitting and trimming entirely, not "fall back to the
 * default" -- see shell_builtins__read()'s own doc comment on how that
 * falls out of the same code with no special case. */
#define SHELL_READ__DEFAULT_IFS " \t\n"

/* True if `c` is one of `ifs`'s characters -- `read`'s only use for $IFS
 * (shell_builtins__read() below): deciding where one field ends and the
 * next begins, and how much leading/trailing whitespace a field strips.
 * This shell doesn't distinguish IFS-whitespace from other IFS characters
 * the way bash itself does (consecutive IFS-whitespace collapses into one
 * separator; a non-whitespace IFS character like a literal ':' instead
 * marks an empty field between two of them) -- a deliberate simplification,
 * since every $IFS this shell's own scripts actually set is either the
 * default or empty. */
static bool shell_builtins__read_is_ifs(const char *ifs, char c) {
    return c != '\0' && strchr(ifs, c) != NULL;
}

/* Reads bytes directly from stdin (bypassing stdio__read_line()'s own
 * newline-terminated, echoing behavior -- echo only makes sense for an
 * interactive line; "read -d" is almost always fed by a pipe/heredoc, like
 * every one of this shell's own callers) until `delimiter` (when
 * `has_delimiter`) or real end-of-input, whichever comes first -- the same
 * EOF stdio__read() itself reports once whatever fed this process' stdin
 * calls stdio__session_close_input() (shell_executor.c's own doc comment on
 * that). `!has_delimiter` ("read -d ''", an empty argument) means read
 * everything up to that real EOF with no byte-level delimiter at all, the
 * "slurp a whole multi-line heredoc into one scalar" mode
 * xmas.ysap.sh's TREE/SIGN/MOON all rely on. Growable, not a fixed
 * SHELL__LINE_MAX buffer, since a slurped heredoc routinely needs more than
 * one line's worth of space -- capped at SHELL__HEREDOC_MAX, the same
 * runaway-input guard an ordinary heredoc body already gets. Returns true
 * (with *out_line heap-owned, NUL-terminated, memory__free()) on a clean
 * read (even an empty one right at EOF, matching stdio__read_line()'s own
 * "empty line" case) or false on real end-of-input with nothing read at
 * all, or out of memory. */
static bool shell_builtins__read_until(bool has_delimiter, char delimiter, char **out_line, size_t *out_len) {
    size_t capacity = 128;
    char *buf = memory__malloc(capacity);
    if (buf == NULL) return false;
    size_t used = 0;
    bool saw_any_byte = false;
    for (;;) {
        char byte;
        size_t got = 0;
        bruce_result_t result = stdio__read(&byte, 1, 100, &got);
        if (result == BRUCE_ERR_TIMEOUT) continue; /* nothing yet -- keep waiting */
        if (result != BRUCE_OK || got == 0) break; /* real EOF (BRUCE_ERR_NOT_FOUND) or a genuine error */
        saw_any_byte = true;
        if (has_delimiter && byte == delimiter) break; /* consumed, not stored -- same as a real line's own '\n' */
        if (used + 1 >= capacity) {
            if (capacity >= SHELL__HEREDOC_MAX) {
                memory__free(buf);
                return false;
            }
            size_t new_capacity = capacity * 2;
            if (new_capacity > SHELL__HEREDOC_MAX) new_capacity = SHELL__HEREDOC_MAX;
            char *grown = memory__realloc(buf, new_capacity);
            if (grown == NULL) {
                memory__free(buf);
                return false;
            }
            buf = grown;
            capacity = new_capacity;
        }
        buf[used++] = byte;
    }
    if (!saw_any_byte) {
        memory__free(buf);
        return false;
    }
    buf[used] = '\0';
    *out_line = buf;
    *out_len = used;
    return true;
}

/* Reads one line from stdin (echoing as it's typed, same as a real
 * terminal's cooked-mode echo -- `read` itself never echoes) with "-r"
 * (accepted but a no-op: this shell's own line-reading never did bash's
 * non-"-r" backslash-continuation/backslash-removal in the first place, so
 * there's no distinct behavior to turn off) and "-d DELIM" (read until
 * DELIM -- or, if DELIM is itself an empty argument, until real end-of-
 * input -- instead of one newline-terminated line; see
 * shell_builtins__read_until()'s own doc comment), then splits the result
 * across argv[..]'s variables per $IFS (shell_builtins__read_is_ifs()).
 * Returns 1 on EOF/read error (no variables are touched), 2 on a bad flag/
 * variable name, else the exit status of the assignment(s). */
static int shell_builtins__read(shell_state_t *state, int argc, char **argv) {
    bool has_delimiter = false;
    char delimiter = '\n';
    int arg_i = 1;
    for (; arg_i < argc; ++arg_i) {
        if (strcmp(argv[arg_i], "-r") == 0) continue;
        if (strcmp(argv[arg_i], "-d") == 0) {
            if (arg_i + 1 >= argc) {
                stdio__printf("shell: read: -d: option requires an argument\n");
                return 2;
            }
            arg_i++;
            has_delimiter = argv[arg_i][0] != '\0';
            delimiter = has_delimiter ? argv[arg_i][0] : '\0';
            continue;
        }
        break;
    }
    for (int i = arg_i; i < argc; ++i) {
        if (!shell_parser__valid_name(argv[i], strlen(argv[i]))) {
            stdio__printf("shell: read: %s: invalid variable name\n", argv[i]);
            return 2;
        }
    }

    char *line = NULL;
    size_t line_len = 0;
    bool used_delim_mode = has_delimiter || delimiter != '\n';
    /* A bare "read" (no "-d" at all) keeps stdio__read_line()'s own
     * interactive-friendly behavior (echo, a fixed SHELL__LINE_MAX cap) --
     * "-d" (any argument, even the default '\n' spelled out explicitly)
     * switches to the byte-level, growable reader above instead, matching
     * the shape every one of this shell's own "-d"-using scripts actually
     * needs (always fed by a pipe/heredoc, never typed interactively). */
    if (!used_delim_mode) {
        char buf[SHELL__LINE_MAX];
        int length = stdio__read_line(buf, sizeof(buf), false);
        if (length < 0) return 1;
        line = shell_builtins__dup(buf, (size_t)length);
        if (line == NULL) {
            stdio__printf("shell: out of memory\n");
            return 1;
        }
        line_len = (size_t)length;
    } else {
        if (!shell_builtins__read_until(has_delimiter, delimiter, &line, &line_len)) return 1;
    }

    const char *ifs = shell_builtins__get(state, "IFS");
    if (ifs == NULL) ifs = SHELL_READ__DEFAULT_IFS;

    char *reply_name = (char *)"REPLY";
    char **targets = arg_i < argc ? argv + arg_i : &reply_name;
    int target_count = arg_i < argc ? argc - arg_i : 1;

    char *cursor = line;
    int status = 0;
    for (int i = 0; i < target_count; ++i) {
        while (*cursor != '\0' && shell_builtins__read_is_ifs(ifs, *cursor)) cursor++;
        bool last = i == target_count - 1;
        char *value_start = cursor;
        char *value_end;
        if (last) {
            value_end = cursor + strlen(cursor);
            while (value_end > value_start && shell_builtins__read_is_ifs(ifs, value_end[-1])) value_end--;
        } else {
            value_end = cursor;
            while (*value_end != '\0' && !shell_builtins__read_is_ifs(ifs, *value_end)) value_end++;
        }
        char saved = *value_end;
        *value_end = '\0';
        status = shell_builtins__set(state, targets[i], value_start);
        *value_end = saved;
        if (status != 0) break;
        cursor = value_end;
    }
    memory__free(line);
    return status;
}

/* The "getopts OPTSTRING NAME [arg ...]" builtin -- a small, bash-compatible
 * subset: supports OPTSTRING's leading ':' for "silent" error reporting
 * (OPTARG/NAME carry the bad option instead of this builtin printing its own
 * message), a "letter:" entry requiring an argument (either the rest of the
 * same word, e.g. "-cvalue", or the next one, e.g. "-c value"), and "--"
 * ending option processing. Does NOT support bash's combined short flags in
 * one word (e.g. "-hc" meaning both "-h" and "-c") -- that needs an extra
 * piece of state (a mid-word character offset alongside OPTIND) this
 * implementation doesn't keep; every option this shell's own scripts use
 * getopts for is its own separate word, matching the common, simpler
 * convention real-world scripts (including this feature's original target,
 * xmas.ysap.sh) already follow. $OPTIND/$OPTARG are ordinary scalar
 * variables (shell_builtins__get()/set()) -- nothing getopts-specific about
 * their storage -- so "local OPTIND OPTARG" before a function's own
 * "while getopts ..." loop already gives it a fresh, isolated copy via the
 * existing `local` mechanism, same as any other variable.
 *
 * With no explicit `arg`s, parses this call's own positional parameters
 * (state->positional[], i.e. "$@") -- the common case, and the only one
 * xmas.ysap.sh's own "while getopts 'c:hs:' opt; do ... done" (no trailing
 * args) relies on. Returns 0 and sets NAME to the option character (and
 * OPTARG, for one that takes an argument) each time an option is
 * successfully parsed; returns 1 (ending the usual "while getopts ...; do"
 * loop) once every argument is consumed, or at the first argument that
 * doesn't start with '-' at all (left unconsumed -- OPTIND still points at
 * it, for a "shift $((OPTIND - 1))" idiom afterward to hand it to the
 * caller as an ordinary positional argument) or is exactly "--" (consumed,
 * OPTIND advances past it). */
static int shell_builtins__getopts(shell_state_t *state, int argc, char **argv) {
    if (argc < 3) {
        stdio__printf("shell: usage: getopts optstring name [arg ...]\n");
        return 2;
    }
    const char *optstring = argv[1];
    const char *name = argv[2];
    if (!shell_parser__valid_name(name, strlen(name))) {
        stdio__printf("shell: getopts: %s: not a valid identifier\n", name);
        return 2;
    }
    char **args;
    int arg_count;
    if (argc > 3) {
        args = argv + 3;
        arg_count = argc - 3;
    } else {
        args = state->positional;
        arg_count = state->positional_count;
    }

    const char *optind_text = shell_builtins__get(state, "OPTIND");
    long optind = optind_text != NULL ? strtol(optind_text, NULL, 10) : 1;
    if (optind < 1) optind = 1;

    bool silent = optstring[0] == ':';
    const char *opts = silent ? optstring + 1 : optstring;

    const char *current = optind <= arg_count ? args[optind - 1] : NULL;
    bool is_double_dash = current != NULL && strcmp(current, "--") == 0;
    bool end_of_options = current == NULL || current[0] != '-' || current[1] == '\0' || is_double_dash;
    if (end_of_options) {
        /* "--" is consumed (OPTIND moves past it); any other non-option
         * word, or simply running out of them, is left in place for the
         * caller's own "shift $((OPTIND - 1))" to pick up. Checked here,
         * not left to fall through to the ordinary option-letter path below
         * (which would otherwise treat it as option '-', its second
         * character): both of "--"'s characters pass that path's own
         * "starts with '-' and has a second character" check, so without
         * `is_double_dash` folded into this condition, "--" would never
         * reach this branch at all.
         *
         * OPTIND is written unconditionally here, even when it isn't
         * moving (the common "first arg isn't an option at all" case) --
         * `optind` above already defaults to 1 when $OPTIND comes back
         * unset/unparseable, but that default only lives in this
         * function's own local C variable until something writes it back.
         * The standard "local OPTIND OPTARG" idiom before a function's own
         * "while getopts ...; do ... done" (see this function's own doc
         * comment) deliberately leaves the script-visible $OPTIND unset on
         * entry, specifically so a subsequent "shift $((OPTIND - 1))"
         * right after the loop can rely on it -- skipping the write here
         * left that $OPTIND unset forever whenever the very first arg
         * isn't an option, breaking exactly that idiom. */
        char next[16];
        snprintf(next, sizeof(next), "%ld", is_double_dash ? optind + 1 : optind);
        (void)shell_builtins__set(state, "OPTIND", next);
        (void)shell_builtins__set(state, name, "?");
        return 1;
    }

    char opt = current[1];
    const char *found = strchr(opts, opt);
    char opt_text[2] = {opt, '\0'};
    if (found == NULL || opt == ':') {
        if (silent) {
            (void)shell_builtins__set(state, name, "?");
            (void)shell_builtins__set(state, "OPTARG", opt_text);
        } else {
            stdio__printf("shell: illegal option -- %c\n", opt);
            (void)shell_builtins__set(state, name, "?");
        }
        char next[16];
        snprintf(next, sizeof(next), "%ld", optind + 1);
        (void)shell_builtins__set(state, "OPTIND", next);
        return 0;
    }

    bool needs_arg = found[1] == ':';
    if (!needs_arg) {
        char next[16];
        snprintf(next, sizeof(next), "%ld", optind + 1);
        (void)shell_builtins__set(state, "OPTIND", next);
        return shell_builtins__set(state, name, opt_text);
    }

    const char *optarg_value;
    long new_optind;
    if (current[2] != '\0') {
        /* "-cvalue" -- the argument is the rest of this same word. */
        optarg_value = current + 2;
        new_optind = optind + 1;
    } else if (optind < arg_count) {
        /* "-c value" -- the argument is the next word. */
        optarg_value = args[optind];
        new_optind = optind + 2;
    } else {
        if (silent) {
            (void)shell_builtins__set(state, name, ":");
            (void)shell_builtins__set(state, "OPTARG", opt_text);
        } else {
            stdio__printf("shell: option requires an argument -- %c\n", opt);
            (void)shell_builtins__set(state, name, "?");
        }
        char next[16];
        snprintf(next, sizeof(next), "%ld", optind + 1);
        (void)shell_builtins__set(state, "OPTIND", next);
        return 0;
    }
    char next[16];
    snprintf(next, sizeof(next), "%ld", new_optind);
    int status = shell_builtins__set(state, "OPTARG", optarg_value);
    if (status == 0) status = shell_builtins__set(state, "OPTIND", next);
    if (status == 0) status = shell_builtins__set(state, name, opt_text);
    return status;
}

/* Adds `name` to the innermost active function call's `local` frame the
 * first time it's localized during that call, snapshotting whatever value
 * (if any) it currently holds so shell_compound__call_function() can put it
 * back -- or unset `name` entirely, if it didn't exist before -- once the
 * call returns. A second `local name` for the same name within the same
 * call is a no-op here (the call already knows what to restore to); the
 * caller still goes on to perform the actual assignment either way, same
 * as bash re-localizing (and reassigning) an already-local name. */
static int shell_builtins__local_track(shell_state_t *state, const char *name) {
    shell_local_frame_t *frame = state->local_frame;
    for (size_t i = 0; i < frame->count; ++i) {
        if (strcmp(frame->entries[i].name, name) == 0) return 0;
    }
    if (frame->count >= SHELL__MAX_VARIABLES) {
        stdio__printf("shell: local: too many local variables\n");
        return 1;
    }
    if (frame->count >= frame->capacity) {
        size_t new_capacity = frame->capacity == 0 ? 4 : frame->capacity * 2;
        if (new_capacity > SHELL__MAX_VARIABLES) new_capacity = SHELL__MAX_VARIABLES;
        shell_local_entry_t *grown = memory__realloc(frame->entries, new_capacity * sizeof(*grown));
        if (grown == NULL) {
            stdio__printf("shell: out of memory\n");
            return 1;
        }
        frame->entries = grown;
        frame->capacity = new_capacity;
    }
    char *name_copy = shell_builtins__dup(name, strlen(name));
    if (name_copy == NULL) {
        stdio__printf("shell: out of memory\n");
        return 1;
    }
    const char *previous = shell_builtins__get(state, name);
    char *previous_copy = NULL;
    if (previous != NULL) {
        previous_copy = shell_builtins__dup(previous, strlen(previous));
        if (previous_copy == NULL) {
            memory__free(name_copy);
            stdio__printf("shell: out of memory\n");
            return 1;
        }
    }
    frame->entries[frame->count].name = name_copy;
    frame->entries[frame->count].previous_value = previous_copy;
    frame->count++;
    return 0;
}

/* True if `word` has the shape of a bare array-literal assignment prefix --
 * "NAME=" or "NAME+=" with nothing after the '='/'+=' at all. Duplicated
 * from shell_executor.c's own identical, `static`, same-named check (not
 * exported there, and small enough that sharing it isn't worth a header
 * change) -- shell_builtins__local() below needs this same shape test for
 * "local NAME=(elem...)", which shell_parser.c's tokenizer hands it as the
 * separate words "NAME=", "(", elements..., ")" (a bare, unquoted '(' is
 * always its own one-character word), the same way a plain top-level
 * "NAME=(...)" array literal already arrives at shell_executor__dispatch(). */
static bool shell_builtins__is_array_literal_prefix(const char *word, bool *out_append) {
    size_t length = strlen(word);
    if (length == 0 || word[length - 1] != '=') return false;
    bool append = length >= 2 && word[length - 2] == '+';
    size_t name_length = length - (append ? 2u : 1u);
    if (name_length == 0 || !shell_parser__valid_name(word, name_length)) return false;
    *out_append = append;
    return true;
}

/* `local NAME[=value]...`: only valid while a function call is executing --
 * state->local_frame is set up around the body's run by
 * shell_compound__call_function() (see shell_local_frame_t in
 * shell_internal.h) and is NULL at top level, the same boundary
 * state->positional already uses. Declares each NAME as shadowing whatever
 * it held before -- or as freshly unset, if it wasn't set at all -- for the
 * rest of this call, same as bash. A bare NAME (no "=value") behaves like
 * bash's own "local x": it starts out empty, distinct from whatever a
 * same-named variable outside this call might hold.
 *
 * "local NAME=(elem...)"/"local NAME+=(elem...)" is a special case: arrays
 * (shell_array.h) live in their own separate state->arrays[] table, not
 * state->variables[], so shell_builtins__local_track()'s snapshot/restore
 * (built for the scalar table) can't scope one the way it does an ordinary
 * local scalar -- the array this creates/updates is really global once this
 * call returns, a known, narrower gap than real bash's "local -a". Still
 * far better than the alternative of erroring out: without this, each of
 * the tokenizer's separate words for the literal -- "NAME=", "(", every
 * element, ")" -- would otherwise be walked one at a time below as if each
 * were its own bare `local` NAME, and that lone trailing ")" fails
 * shell_parser__valid_name() outright (real-world fallout: xmas.ysap.sh's
 * own "local snowflakes=()" before its animation loop). */
static int shell_builtins__local(shell_state_t *state, int argc, char **argv) {
    if (state->local_frame == NULL) {
        stdio__printf("shell: local: can only be used inside a function\n");
        return 1;
    }
    for (int i = 1; i < argc; ++i) {
        bool append = false;
        if (i + 1 < argc && strcmp(argv[i + 1], "(") == 0 &&
            shell_builtins__is_array_literal_prefix(argv[i], &append)) {
            size_t name_length = strlen(argv[i]) - (append ? 2u : 1u);
            char array_name[SHELL__ARRAY_NAME_MAX];
            if (name_length >= sizeof(array_name)) {
                stdio__printf("shell: array name too long\n");
                return 2;
            }
            memcpy(array_name, argv[i], name_length);
            array_name[name_length] = '\0';
            int close = i + 2;
            while (close < argc && strcmp(argv[close], ")") != 0) close++;
            if (close >= argc) {
                stdio__printf("shell: local: missing ')'\n");
                return 2;
            }
            int status;
            if (append) {
                status = 0;
                for (int k = i + 2; k < close && status == 0; ++k) {
                    status = shell_array__append(state, array_name, argv[k]);
                }
            } else {
                status = shell_array__assign(state, array_name, argv + i + 2, (size_t)(close - (i + 2)));
            }
            if (status != 0) return status;
            i = close;
            continue;
        }
        char *equals = strchr(argv[i], '=');
        const char *name = argv[i];
        char name_buffer[SHELL__VARIABLE_NAME_MAX];
        if (equals != NULL) {
            size_t length = (size_t)(equals - argv[i]);
            if (length >= sizeof(name_buffer) || !shell_parser__valid_name(argv[i], length)) {
                stdio__printf("shell: invalid variable name\n");
                return 2;
            }
            memcpy(name_buffer, argv[i], length);
            name_buffer[length] = '\0';
            name = name_buffer;
        } else if (!shell_parser__valid_name(name, strlen(name))) {
            stdio__printf("shell: invalid variable name\n");
            return 2;
        }
        int status = shell_builtins__local_track(state, name);
        if (status != 0) return status;
        status = shell_builtins__set(state, name, equals != NULL ? equals + 1 : "");
        if (status != 0) return status;
    }
    return 0;
}

/* The three trap slots this shell tracks -- see state->trap_exit/trap_int/
 * trap_term in shell_internal.h. EXIT is bash's own pseudo-signal name for
 * "this shell/script run is ending", not a real bruce_process_signal_t. */
typedef enum {
    SHELL_TRAP_EXIT,
    SHELL_TRAP_INT,
    SHELL_TRAP_TERM,
} shell_trap_kind_t;

/* Resolves a `trap` SIGSPEC to one of the three slots above: "EXIT" or "0"
 * for the pseudo-signal, or INT/TERM by name (optional "SIG" prefix,
 * case-insensitive) or number -- the same acceptance
 * shell_jobs__parse_signal() gives `kill`'s SIGSPEC. KILL is deliberately
 * never accepted here: it isn't catchable by a real process either, so
 * `trap ... KILL` has nothing to hook -- rejected the same way bash's own
 * trap rejects it. */
static bool shell_builtins__parse_trap_signal(const char *text, shell_trap_kind_t *out_kind) {
    if (text == NULL || text[0] == '\0') return false;
    if (strcmp(text, "0") == 0) {
        *out_kind = SHELL_TRAP_EXIT;
        return true;
    }
    const char *name = text;
    if (strncasecmp(name, "SIG", 3) == 0 && name[3] != '\0') name += 3;
    if (strcasecmp(name, "EXIT") == 0) {
        *out_kind = SHELL_TRAP_EXIT;
        return true;
    }
    if (strcasecmp(name, "INT") == 0) {
        *out_kind = SHELL_TRAP_INT;
        return true;
    }
    if (strcasecmp(name, "TERM") == 0) {
        *out_kind = SHELL_TRAP_TERM;
        return true;
    }
    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (end == text || *end != '\0') return false;
    if (value == BRUCE_PROCESS_SIGNAL_INT) {
        *out_kind = SHELL_TRAP_INT;
        return true;
    }
    if (value == BRUCE_PROCESS_SIGNAL_TERM) {
        *out_kind = SHELL_TRAP_TERM;
        return true;
    }
    return false;
}

static const char *shell_builtins__trap_name(shell_trap_kind_t kind) {
    switch (kind) {
        case SHELL_TRAP_EXIT: return "EXIT";
        case SHELL_TRAP_INT: return "INT";
        case SHELL_TRAP_TERM: return "TERM";
    }
    return "";
}

static char **shell_builtins__trap_slot(shell_state_t *state, shell_trap_kind_t kind) {
    switch (kind) {
        case SHELL_TRAP_EXIT: return &state->trap_exit;
        case SHELL_TRAP_INT: return &state->trap_int;
        case SHELL_TRAP_TERM: return &state->trap_term;
    }
    return NULL;
}

/* `trap` (bare): lists every trap currently set, bash's own "trap -p"
 * format ("trap -- 'ACTION' SIGSPEC" per line) -- a slot that's NULL (no
 * trap set, the default disposition) is skipped entirely, but one that's ""
 * (explicitly ignored via `trap '' SIGSPEC`) is still listed, matching
 * bash's own distinction between the two.
 * `trap -l`: lists the signal names this trap implementation understands.
 * `trap ACTION SIGSPEC...`: sets ACTION (run through shell_compound__run()
 * verbatim when the trap fires) for every SIGSPEC given; ACTION == "-"
 * resets those slots back to the default instead of setting a literal "-"
 * action, matching bash. */
static int shell_builtins__trap(shell_state_t *state, int argc, char **argv) {
    if (argc == 1) {
        static const shell_trap_kind_t kinds[] = {SHELL_TRAP_EXIT, SHELL_TRAP_INT, SHELL_TRAP_TERM};
        for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
            char **slot = shell_builtins__trap_slot(state, kinds[i]);
            if (*slot == NULL) continue;
            stdio__printf("trap -- '%s' %s\n", *slot, shell_builtins__trap_name(kinds[i]));
        }
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "-l") == 0) {
        stdio__printf("EXIT\nINT\nTERM\n");
        return 0;
    }
    if (argc < 3) {
        stdio__printf("shell: trap: usage: trap [-l] [ACTION SIGSPEC...]\n");
        return 2;
    }
    const char *action = argv[1];
    bool reset = strcmp(action, "-") == 0;
    for (int i = 2; i < argc; ++i) {
        shell_trap_kind_t kind;
        if (!shell_builtins__parse_trap_signal(argv[i], &kind)) {
            stdio__printf("shell: trap: %s: invalid signal specification\n", argv[i]);
            return 2;
        }
        char **slot = shell_builtins__trap_slot(state, kind);
        memory__free(*slot);
        if (reset) {
            *slot = NULL;
            continue;
        }
        *slot = shell_builtins__dup(action, strlen(action));
        if (*slot == NULL) {
            stdio__printf("shell: out of memory\n");
            return 1;
        }
    }
    return 0;
}

void shell_builtins__fire_exit_trap(shell_state_t *state) {
    if (state->trap_exit_fired || state->trap_exit == NULL || state->trap_exit[0] == '\0') {
        state->trap_exit_fired = true;
        return;
    }
    state->trap_exit_fired = true;
    bool was_exit_requested = state->exit_requested;
    int saved_status = state->exit_status;
    /* Cleared so shell_compound__run_sequence() actually executes the trap
     * body instead of immediately unwinding as if this run were still
     * ending from whatever set exit_requested before this call. */
    state->exit_requested = false;
    (void)shell_compound__run(state, state->trap_exit, NULL, 0);
    if (!state->exit_requested) {
        /* The trap action didn't itself call `exit` -- restore the status
         * this run was already ending with before the trap fired. */
        state->exit_requested = was_exit_requested;
        state->exit_status = saved_status;
    }
    /* else: the trap action called `exit M` itself -- exit_requested/
     * exit_status already hold that, exactly the override bash gives an
     * EXIT trap that calls exit. */
}

bool shell_builtins__fire_signal_trap(shell_state_t *state, bruce_process_signal_t signal) {
    shell_trap_kind_t kind;
    if (signal == BRUCE_PROCESS_SIGNAL_INT) {
        kind = SHELL_TRAP_INT;
    } else if (signal == BRUCE_PROCESS_SIGNAL_TERM) {
        kind = SHELL_TRAP_TERM;
    } else {
        return false;
    }
    char **slot = shell_builtins__trap_slot(state, kind);
    if (*slot == NULL) return false;
    (void)process__clear_signal();
    if ((*slot)[0] != '\0') (void)shell_compound__run(state, *slot, NULL, 0);
    return true;
}

/* Decodes printf-style backslash escapes: `\\`, `\a`, `\b`, `\e`, `\f`,
 * `\n`, `\r`, `\t`, `\v`, `\"` (kept as a literal quote, so a shell-quoted
 * FORMAT that embeds one round-trips), `\NNN` (1-3 octal digits) and `\xHH`
 * (1-2 hex digits). An unrecognized backslash sequence -- including a
 * trailing lone `\` -- is left exactly as written (backslash and all)
 * rather than being treated as an error, matching bash's own leniency here.
 * Reused for both FORMAT itself (once, up front) and each `%b` ARGUMENT.
 * Writes into `dest`, which the caller must size to at least `length` bytes
 * -- every case here consumes at least as many source bytes as it emits --
 * and returns the decoded length (`dest` is *not* NUL-terminated). */
static size_t shell_builtins__printf_unescape(const char *src, size_t length, char *dest) {
    size_t out = 0;
    for (size_t i = 0; i < length; ++i) {
        if (src[i] != '\\' || i + 1 >= length) {
            dest[out++] = src[i];
            continue;
        }
        char c = src[++i];
        switch (c) {
            case '\\': dest[out++] = '\\'; break;
            case 'a': dest[out++] = '\a'; break;
            case 'b': dest[out++] = '\b'; break;
            case 'e': dest[out++] = '\033'; break;
            case 'f': dest[out++] = '\f'; break;
            case 'n': dest[out++] = '\n'; break;
            case 'r': dest[out++] = '\r'; break;
            case 't': dest[out++] = '\t'; break;
            case 'v': dest[out++] = '\v'; break;
            case '"': dest[out++] = '"'; break;
            case 'x': {
                int value = 0, digits = 0;
                while (digits < 2 && i + 1 < length && isxdigit((unsigned char)src[i + 1])) {
                    char h = src[++i];
                    int nibble = isdigit((unsigned char)h) ? h - '0' : tolower((unsigned char)h) - 'a' + 10;
                    value = value * 16 + nibble;
                    digits++;
                }
                if (digits == 0) {
                    dest[out++] = '\\';
                    dest[out++] = 'x';
                } else {
                    dest[out++] = (char)value;
                }
                break;
            }
            default:
                if (c >= '0' && c <= '7') {
                    int value = c - '0', digits = 1;
                    while (digits < 3 && i + 1 < length && src[i + 1] >= '0' && src[i + 1] <= '7') {
                        value = value * 8 + (src[++i] - '0');
                        digits++;
                    }
                    dest[out++] = (char)value;
                } else {
                    dest[out++] = '\\';
                    dest[out++] = c;
                }
                break;
        }
    }
    return out;
}

/* Parses one printf-style conversion starting at format[*i] == '%':
 * optional flags (`-+ 0#`), optional width, optional `.` + precision, then
 * the conversion character itself -- `*` (dynamic width/precision pulled
 * from an argument) isn't recognized as a flag/digit, so a specifier using
 * it falls through to the "invalid" return below, same as any other
 * unsupported conversion character. On success, copies the whole
 * specifier -- leading '%' through the conversion character -- into `spec`
 * (NUL-terminated) and returns the conversion character; advances *i to
 * just past it. Returns 0 (and still advances *i, past whatever it did
 * recognize) if the specifier is malformed or its conversion character
 * isn't one of "diouxXcsb%". */
static char shell_builtins__printf_spec(const char *format, size_t length, size_t *i, char *spec, size_t spec_cap) {
    size_t start = *i;
    size_t pos = start + 1;
    /* format[pos] != '\0' guards every strchr() below against its one
     * gotcha: strchr(s, '\0') always "matches" (the needle string's own
     * terminator), which would otherwise treat an embedded NUL byte -- from
     * a `\0` octal escape decoded into the middle of FORMAT -- as a valid
     * flag or conversion character instead of the garbage byte it is. */
    while (pos < length && format[pos] != '\0' && strchr("-+ 0#", format[pos]) != NULL) pos++;
    while (pos < length && isdigit((unsigned char)format[pos])) pos++;
    if (pos < length && format[pos] == '.') {
        pos++;
        while (pos < length && isdigit((unsigned char)format[pos])) pos++;
    }
    if (pos >= length || format[pos] == '\0' || strchr("diouxXcsb%", format[pos]) == NULL) {
        *i = pos < length ? pos + 1 : pos;
        return 0;
    }
    char conv = format[pos];
    size_t spec_len = pos - start + 1;
    *i = pos + 1;
    if (spec_len + 1 > spec_cap) return 0; /* absurd width/precision -- bail rather than overflow spec */
    memcpy(spec, format + start, spec_len);
    spec[spec_len] = '\0';
    return conv;
}

/* `strtol(..., 0)`, same base-0 (plain decimal or a 0x/0-prefixed literal)
 * convention shell_arith.c's own number parsing uses; an empty or entirely
 * non-numeric ARG is silently 0 rather than an error, same leniency
 * shell_arith.c already applies elsewhere. */
static long shell_builtins__printf_parse_long(const char *text) {
    if (text == NULL || text[0] == '\0') return 0;
    char *end = NULL;
    return strtol(text, &end, 0);
}

/* `printf FORMAT [ARGUMENT...]`: bash-style formatted output. FORMAT's
 * backslash escapes are decoded once up front (see
 * shell_builtins__printf_unescape()), then scanned left to right, copying
 * literal text through unchanged and consuming one ARGUMENT per conversion
 * (`%%` consumes none). If ARGUMENTs remain once FORMAT is exhausted, the
 * whole of FORMAT runs again against them, repeating until every ARGUMENT
 * has been consumed -- bash's own recycling behavior -- but only when
 * FORMAT contains at least one argument-consuming conversion; otherwise it
 * always runs exactly once no matter how many ARGUMENTs were given, same as
 * bash ("printf hi extra" prints "hi" once, not twice). A conversion with
 * no ARGUMENT left to consume (either because none were given at all, or
 * this is the last, short pass of a recycle) uses "" (or, for the numeric
 * conversions, the same string parsed as 0) rather than erroring, matching
 * bash's own "not enough arguments" fallback. Supports `%s`, `%b` (like
 * `%s`, but backslash-decodes the argument first), `%c`, `%d`/`%i`, `%o`,
 * `%u`, `%x`/`%X`, and `%%`, each with the usual flags/width/precision
 * (parsed but not interpreted here -- passed straight through to the
 * underlying vsnprintf via a per-conversion sub-format built from the
 * matched specifier). Not implemented: `-v NAME` (assign into a variable
 * instead of printing), floating-point conversions (`%e/%f/%g` and
 * friends), `%(FORMAT)T` (strftime), and `*` dynamic width/precision. */
static int shell_builtins__printf(int argc, char **argv) {
    if (argc < 2) {
        stdio__printf("shell: printf: usage: printf FORMAT [ARGUMENT...]\n");
        return 2;
    }
    const char *raw_format = argv[1];
    size_t raw_length = strlen(raw_format);
    char *format = memory__malloc(raw_length + 1);
    if (format == NULL) {
        stdio__printf("shell: out of memory\n");
        return 1;
    }
    size_t format_length = shell_builtins__printf_unescape(raw_format, raw_length, format);
    format[format_length] = '\0';

    int arg_index = 2;
    bool any_conversion = false;
    int status = 0;
    int consumed_before_pass;
    do {
        consumed_before_pass = arg_index;
        for (size_t i = 0; i < format_length;) {
            if (format[i] != '%') {
                (void)stdio__write(&format[i], 1);
                i++;
                continue;
            }
            size_t start = i;
            char spec[32];
            char conv = shell_builtins__printf_spec(format, format_length, &i, spec, sizeof(spec));
            if (conv == 0) {
                stdio__printf("shell: printf: %.*s: invalid format\n", (int)(i - start), format + start);
                status = 1;
                goto done;
            }
            if (conv == '%') {
                (void)stdio__write("%", 1);
                continue;
            }
            any_conversion = true;
            const char *arg = arg_index < argc ? argv[arg_index++] : "";
            char sub_spec[40];
            size_t spec_length = strlen(spec);
            switch (conv) {
                case 's': stdio__printf(spec, arg); break;
                case 'b': {
                    size_t arg_length = strlen(arg);
                    char *decoded = memory__malloc(arg_length + 1);
                    if (decoded == NULL) {
                        stdio__printf("shell: out of memory\n");
                        status = 1;
                        goto done;
                    }
                    size_t decoded_length = shell_builtins__printf_unescape(arg, arg_length, decoded);
                    decoded[decoded_length] = '\0';
                    memcpy(sub_spec, spec, spec_length - 1);
                    sub_spec[spec_length - 1] = 's';
                    sub_spec[spec_length] = '\0';
                    stdio__printf(sub_spec, decoded);
                    memory__free(decoded);
                    break;
                }
                /* An empty ARG has no "first character" -- bash's own %c
                 * prints nothing for one rather than a literal NUL byte. */
                case 'c':
                    if (arg[0] != '\0') stdio__printf(spec, (int)(unsigned char)arg[0]);
                    break;
                case 'd':
                case 'i':
                    memcpy(sub_spec, spec, spec_length - 1);
                    sub_spec[spec_length - 1] = 'l';
                    sub_spec[spec_length] = conv;
                    sub_spec[spec_length + 1] = '\0';
                    stdio__printf(sub_spec, shell_builtins__printf_parse_long(arg));
                    break;
                case 'o':
                case 'u':
                case 'x':
                case 'X':
                    memcpy(sub_spec, spec, spec_length - 1);
                    sub_spec[spec_length - 1] = 'l';
                    sub_spec[spec_length] = conv;
                    sub_spec[spec_length + 1] = '\0';
                    stdio__printf(sub_spec, (unsigned long)shell_builtins__printf_parse_long(arg));
                    break;
                default: break; /* unreachable -- shell_builtins__printf_spec() only returns "diouxXcsb%" */
            }
        }
    } while (any_conversion && arg_index < argc && arg_index > consumed_before_pass);
done:
    memory__free(format);
    return status;
}

bool shell_builtins__is_builtin(const char *name) {
    for (size_t i = 0; i < sizeof(s_shell_builtins) / sizeof(s_shell_builtins[0]); ++i) {
        if (strcmp(name, s_shell_builtins[i].name) == 0) return true;
    }
    return false;
}

size_t shell_builtins__count(void) {
    return sizeof(s_shell_builtins) / sizeof(s_shell_builtins[0]);
}

const char *shell_builtins__name(size_t index) {
    return index < shell_builtins__count() ? s_shell_builtins[index].name : NULL;
}

const char *shell_builtins__description(size_t index) {
    return index < shell_builtins__count() ? s_shell_builtins[index].description : NULL;
}

/* "tput cols" / "tput lines" -- BruceOS has no standalone `tput` program at
 * all (no terminfo database, no ncurses), so a script that calls real
 * "$(tput cols)"/"$(tput lines)" via command substitution -- rather than
 * reading $COLUMNS/$LINES directly, which shell_app.c's own
 * shell__sync_tty_size() already keeps current -- would otherwise get
 * "tput: not found" and an empty result (e.g. xmas.ysap.sh, which overrides
 * a "tput()" shell *function* for direct calls like "tput cup ..." but
 * still shells out to the real "$(tput cols)" to size the terminal; command
 * substitution forks a brand new shell instance with no knowledge of that
 * function, so only a real external/builtin command can answer it there).
 * Every other subcommand (colors, cursor movement, ...) is deliberately
 * left unimplemented -- those need a real terminfo-style capability
 * database this shell doesn't have, and any script that cares already
 * brings its own "tput()" override (as xmas.ysap.sh's own big comment on
 * the subject explains) that only ever needs this builtin for the two
 * numeric queries a function override can't answer for itself.
 *
 * An unsupported subcommand prints nothing at all (just a nonzero exit) --
 * real tput would normally report a missing capability on stderr, outside
 * whatever's capturing its stdout, but this shell has no separate stderr
 * stream to put it on, so printing anything here lands right in the
 * caller's own stdout instead. That matters a great deal for a script like
 * xmas.ysap.sh: "COLOR_TREE=$(tput setaf 2)" (and COLOR_STAR/COLOR_RST/
 * every COLOR_LIGHTS/SNOWFLAKE_COLORS array element) all run via "$(tput
 * setaf N)"/"$(tput sgr0)" *before* the script's own "tput()" function
 * override further down is even defined -- reaching this builtin instead,
 * for every one of them, until that point. An error message here used to
 * get captured as each of those colors' entire value instead of a real
 * ANSI code, corrupting every line of the tree/sign/moon it ever
 * touched -- which is exactly what sent a real device's GUI Terminal app
 * (whose "ESC[?1049h" alternate-screen switch is otherwise honored
 * correctly, confirmed via a clean black screen right after it) straight
 * to a black screen with nothing drawn afterward at all.
 *
 * Checks $COLUMNS/$LINES *first*, falling back to a direct tty__get_size()
 * query only when neither is set to a nonzero value. This matters
 * specifically because this builtin's own caller is routinely a forked
 * "shell -c" command-substitution child (see this function's own doc
 * comment above on why "$(tput cols)" needs a real command at all) -- that
 * child's *own* routed stdio session is the one-shot pipe feeding its
 * captured output back to the parent, not a tty, so tty__isatty() is
 * always false there and a direct query always fails, even though the
 * *parent* shell already knows its own real size and already exports it
 * (shell_app.c's shell__sync_tty_size()) -- shell__state_init() imports
 * every exported variable from this process's environment before this
 * builtin ever runs, so that correct, already-known value is sitting right
 * there in $COLUMNS/$LINES the whole time. Querying tty__get_size()
 * directly first, the way an earlier version of this function did, threw
 * that inherited value away and reported 0 instead -- on real hardware,
 * not just a test harness with no tty of its own at all -- which is
 * exactly what broke "$((RANDOM % COLUMNS))"-style arithmetic in
 * xmas.ysap.sh's own snowfall loop ("modulo by zero", repeating every
 * frame). */
static int shell_builtins__tput(shell_state_t *state, int argc, char **argv) {
    if (argc != 2 || (strcmp(argv[1], "cols") != 0 && strcmp(argv[1], "lines") != 0)) return 2;
    bool want_cols = strcmp(argv[1], "cols") == 0;
    const char *inherited = shell_builtins__get(state, want_cols ? "COLUMNS" : "LINES");
    unsigned value = inherited != NULL ? (unsigned)strtoul(inherited, NULL, 10) : 0;
    if (value == 0) {
        bruce_tty_size_t size;
        value = tty__isatty() && tty__get_size(&size) == BRUCE_OK ? (want_cols ? size.columns : size.rows) : 0;
    }
    stdio__printf("%u\n", value);
    return value != 0 ? 0 : 1;
}

static bool shell_builtins__external_exists(const char *name) {
    size_t count = app_runner__command_count();
    for (size_t i = 0; i < count; ++i) {
        const char *existing = app_runner__command_name(i);
        if (existing != NULL && strcmp(existing, name) == 0) return true;
    }
    return false;
}

/* "command -v NAME": prints NAME and returns 0 if it's a known builtin,
 * function, or registered app; else prints nothing and returns 1 -- e.g.
 * nightfall.ysap.sh's own "if ! command -v ffplay &>/dev/null". Only -v/-V
 * (existence query) is implemented; "command NAME args..." (run NAME
 * bypassing a same-named function) is not. */
static int shell_builtins__command(shell_state_t *state, int argc, char **argv) {
    if (argc == 3 && (strcmp(argv[1], "-v") == 0 || strcmp(argv[1], "-V") == 0)) {
        const char *name = argv[2];
        bool exists = shell_compound__is_function(state, name) || shell_builtins__is_builtin(name) ||
                      shell_builtins__external_exists(name);
        if (exists) stdio__printf("%s\n", name);
        return exists ? 0 : 1;
    }
    return 2;
}

/* "echo [-neE] [ARG ...]" -- bash's builtin, not merely "print the argv
 * joined by spaces": real scripts (e.g. xmas.ysap.sh's own "tput()"
 * override, "echo -n "$ESC[...]"" for every escape sequence it emits) lean
 * on "-n" to suppress the trailing newline just as much as on the text
 * itself. Leading args are consumed as a run of combined "-n"/"-e"/"-E"
 * flags (e.g. "-ne", matching bash's own grammar) for as long as each one
 * is entirely "-" followed by only those three letters; the first arg that
 * doesn't fit that shape -- including a bare "-", "--", or any real content
 * that merely starts with '-' -- ends flag parsing there and is printed as
 * ordinary output, exactly like bash. "-e" decodes backslash escapes in
 * every ARG printed after it via shell_builtins__printf_unescape() (shared
 * with printf's own "%b") -- not a perfect match for bash's "echo -e" (that
 * one wants "\0NNN" for an octal escape, this accepts bare "\NNN" too, same
 * as printf's "%b"), but the same common escape set ("\n"/"\t"/"\e"/"\xHH"/
 * ...) either way. "\c" (stop *all* further output, including the trailing
 * newline) is not implemented -- a real but rare bash extra. */
static int shell_builtins__echo(int argc, char **argv) {
    int i = 1;
    bool suppress_newline = false;
    bool interpret_escapes = false;
    for (; i < argc && argv[i][0] == '-' && argv[i][1] != '\0'; ++i) {
        bool all_flag_chars = true;
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p != 'n' && *p != 'e' && *p != 'E') {
                all_flag_chars = false;
                break;
            }
        }
        if (!all_flag_chars) break;
        for (const char *p = argv[i] + 1; *p != '\0'; ++p) {
            if (*p == 'n') suppress_newline = true;
            else if (*p == 'e') interpret_escapes = true;
            else interpret_escapes = false; /* 'E' */
        }
    }
    bool first = true;
    for (; i < argc; ++i) {
        if (!first) stdio__printf(" ");
        first = false;
        if (!interpret_escapes) {
            stdio__printf("%s", argv[i]);
            continue;
        }
        size_t arg_length = strlen(argv[i]);
        char *decoded = memory__malloc(arg_length + 1u);
        if (decoded == NULL) {
            stdio__printf("%s", argv[i]);
            continue;
        }
        size_t decoded_length = shell_builtins__printf_unescape(argv[i], arg_length, decoded);
        decoded[decoded_length] = '\0';
        stdio__printf("%s", decoded);
        memory__free(decoded);
    }
    if (!suppress_newline) stdio__printf("\n");
    return 0;
}

/* `emit KEY...`: presses each key for the app in front, as its button
 * would (input__press()); names as hotkeys have them, see input__code_by_name(). */
static int shell_builtins__emit(int argc, char **argv) {
    if (argc < 2) {
        stdio__printf("Usage: emit KEY...\n"
                      "Keys: UP DOWN LEFT RIGHT SELECT (OK, ENTER) BACK (EXIT, ESC) MENU HOME DELETE\n"
                      "      PREV NEXT BTN_A BTN_B BTN_C BTN_X BTN_Y BTN_START BTN_SELECT ...\n");
        return 2;
    }
    int32_t codes[16];
    int count = argc - 1 > 16 ? 16 : argc - 1;
    for (int i = 0; i < count; ++i) {
        if (!input__code_by_name(argv[i + 1], &codes[i])) {
            stdio__printf("emit: unknown key '%s'\n", argv[i + 1]);
            return 2;
        }
    }
    for (int i = 0; i < count; ++i) {
        bruce_result_t result = input__press(codes[i]);
        if (result != BRUCE_OK) {
            stdio__printf("emit: %s\n", result__to_string(result));
            return 1;
        }
    }
    return 0;
}

int shell_builtins__run(shell_state_t *state, int argc, char **argv) {
    if (strcmp(argv[0], "emit") == 0) return shell_builtins__emit(argc, argv);
    if (strcmp(argv[0], "echo") == 0) return shell_builtins__echo(argc, argv);
    if (strcmp(argv[0], "printf") == 0) return shell_builtins__printf(argc, argv);
    if (strcmp(argv[0], "tput") == 0) return shell_builtins__tput(state, argc, argv);
    if (strcmp(argv[0], "command") == 0) return shell_builtins__command(state, argc, argv);
    if (strcmp(argv[0], "true") == 0) return 0;
    if (strcmp(argv[0], "false") == 0) return 1;
    if (strcmp(argv[0], "test") == 0 || strcmp(argv[0], "[") == 0 || strcmp(argv[0], "[[") == 0) {
        return shell_condition__run(state, argc, argv);
    }
    if (strcmp(argv[0], "cd") == 0) return shell_builtins__cd(state, argc, argv);
    if (strcmp(argv[0], "set") == 0) {
        if (argc != 1) {
            stdio__printf("shell: set takes no arguments\n");
            return 2;
        }
        for (size_t i = 0; i < state->variable_count; ++i) {
            stdio__printf("%s=%s\n", state->variables[i].name, state->variables[i].value);
        }
        return 0;
    }
    if (strcmp(argv[0], "unset") == 0) {
        if (argc < 2) {
            stdio__printf("shell: unset requires a name\n");
            return 2;
        }
        for (int arg = 1; arg < argc; ++arg) {
            /* "unset NAME[subscript]" -- removes just that one array
             * element (a sparse hole, shell_array__unset_index()), not the
             * whole array; `subscript` is evaluated the same arithmetic way
             * "${NAME[subscript]}" is (shell_parser.c's "${...}" handling),
             * just via shell_arith__eval() directly since this builtin has
             * no `arith` callback of its own to call through. */
            const char *bracket = strchr(argv[arg], '[');
            if (bracket != NULL) {
                size_t name_length = (size_t)(bracket - argv[arg]);
                size_t total_length = strlen(argv[arg]);
                if (total_length == 0 || argv[arg][total_length - 1] != ']' || name_length == 0 ||
                    !shell_parser__valid_name(argv[arg], name_length)) {
                    stdio__printf("shell: unset: invalid array subscript\n");
                    return 2;
                }
                char name[SHELL__ARRAY_NAME_MAX];
                if (name_length >= sizeof(name)) {
                    stdio__printf("shell: array name too long\n");
                    return 2;
                }
                memcpy(name, argv[arg], name_length);
                name[name_length] = '\0';
                size_t expr_length = total_length - name_length - 2; /* minus '[' and the trailing ']' */
                long index = 0;
                const char *arith_error = NULL;
                if (!shell_arith__eval(state, bracket + 1, expr_length, &index, &arith_error)) {
                    stdio__printf("shell: unset: %s\n", arith_error != NULL ? arith_error : "invalid array subscript");
                    return 2;
                }
                shell_array__unset_index(state, name, index > 0 ? (size_t)index : 0);
                continue;
            }
            if (!shell_parser__valid_name(argv[arg], strlen(argv[arg]))) {
                stdio__printf("shell: invalid variable name\n");
                return 2;
            }
            shell_array__unset(state, argv[arg]); /* a no-op if `argv[arg]` is actually a scalar, or unset already */
            shell_builtins__unset(state, argv[arg]);
        }
        return 0;
    }
    if (strcmp(argv[0], "export") == 0) {
        if (argc < 2) {
            stdio__printf("shell: export requires NAME=value\n");
            return 2;
        }
        for (int i = 1; i < argc; ++i) {
            char *equals = strchr(argv[i], '=');
            int status = equals != NULL ? shell_builtins__assignment(state, argv[i]) : 0;
            const char *name = argv[i];
            char name_buffer[SHELL__VARIABLE_NAME_MAX];
            if (equals != NULL) {
                size_t length = (size_t)(equals - argv[i]);
                if (length >= sizeof(name_buffer)) return 2;
                memcpy(name_buffer, argv[i], length);
                name_buffer[length] = '\0';
                name = name_buffer;
            } else if (!shell_parser__valid_name(name, strlen(name))) {
                stdio__printf("shell: invalid variable name\n");
                return 2;
            }
            if (status == 0) status = shell_builtins__export(state, name);
            if (status != 0) return status;
        }
        return 0;
    }
    if (strcmp(argv[0], "help") == 0) {
        if (argc != 1) {
            stdio__printf("shell: help takes no arguments; use man <command>\n");
            return 2;
        }
        return shell_executor__page_help();
    }
    if (strcmp(argv[0], "clear") == 0) {
        if (argc != 1) {
            stdio__printf("shell: clear takes no arguments\n");
            return 2;
        }
        /* Erase the screen and home the cursor, matching a real terminal's
         * `clear` -- erasing alone leaves the cursor wherever the last
         * program left it, so the next prompt would draw mid-screen under a
         * blank top half instead of at row 0. */
        (void)stdio__write("\033[2J\033[H", 7);
        return 0;
    }
    if (strcmp(argv[0], "reset") == 0) {
        if (argc != 1) {
            stdio__printf("shell: reset takes no arguments\n");
            return 2;
        }
        /* Full terminal reset (RIS): unlike `clear`, this also drops any
         * SGR attributes/colors a foreground program left set (e.g. a TUI
         * app killed mid-render before it could restore the terminal) and
         * leaves the alternate screen if it's still active -- the on-device
         * equivalent of a real terminal's `reset` command. */
        (void)stdio__write("\033c", 2);
        return 0;
    }
    if (strcmp(argv[0], "exit") == 0) {
        int status = state->last_status;
        if (argc > 2) {
            stdio__printf("shell: exit: too many arguments\n");
            return 2;
        }
        if (argc == 2) {
            char *end = NULL;
            errno = 0;
            long parsed = strtol(argv[1], &end, 10);
            if (errno != 0 || end == argv[1] || *end != '\0' || parsed < INT_MIN || parsed > INT_MAX) {
                stdio__printf("shell: exit: numeric argument required\n");
                status = 2;
            } else {
                status = (int)((unsigned long)parsed & 0xffu);
            }
        }
        state->exit_requested = true;
        state->exit_status = status;
        return status;
    }
    if (strcmp(argv[0], "break") == 0) {
        if (argc > 2) {
            stdio__printf("shell: break: too many arguments\n");
            return 2;
        }
        long levels = 1;
        if (argc == 2) {
            char *end = NULL;
            errno = 0;
            levels = strtol(argv[1], &end, 10);
            if (errno != 0 || end == argv[1] || *end != '\0' || levels < 1 || levels > INT_MAX) {
                stdio__printf("shell: break: numeric argument required\n");
                return 2;
            }
        }
        /* Only meaningful inside a for/while loop -- shell_compound__run()
         * catches (and warns about) a break_requested that outlives every
         * loop it could apply to. */
        state->break_requested = (int)levels;
        return 0;
    }
    if (strcmp(argv[0], "continue") == 0) {
        if (argc > 2) {
            stdio__printf("shell: continue: too many arguments\n");
            return 2;
        }
        long levels = 1;
        if (argc == 2) {
            char *end = NULL;
            errno = 0;
            levels = strtol(argv[1], &end, 10);
            if (errno != 0 || end == argv[1] || *end != '\0' || levels < 1 || levels > INT_MAX) {
                stdio__printf("shell: continue: numeric argument required\n");
                return 2;
            }
        }
        /* Only meaningful inside a for/while loop -- shell_compound__run()
         * catches (and warns about) a continue_requested that outlives
         * every loop it could apply to, the same way it does for
         * break_requested. */
        state->continue_requested = (int)levels;
        return 0;
    }
    if (strcmp(argv[0], "return") == 0) {
        if (argc > 2) {
            stdio__printf("shell: return: too many arguments\n");
            return 2;
        }
        int status = state->last_status;
        if (argc == 2) {
            char *end = NULL;
            errno = 0;
            long parsed = strtol(argv[1], &end, 10);
            if (errno != 0 || end == argv[1] || *end != '\0' || parsed < INT_MIN || parsed > INT_MAX) {
                stdio__printf("shell: return: numeric argument required\n");
                return 2;
            }
            status = (int)((unsigned long)parsed & 0xffu);
        }
        /* Only meaningful inside a function call -- state->local_frame is
         * only ever non-NULL for the duration of
         * shell_compound__call_function()'s own body run (see its doc
         * comment), the same signal `local` already relies on to find "the
         * currently executing call". Unlike break/continue, this is checked
         * (and rejected) right here rather than deferred to some later
         * unwind-boundary check: a stray "return" has nothing to propagate
         * into in the first place. */
        if (state->local_frame == NULL) {
            stdio__printf("shell: return: can only `return' from a function\n");
            return 1;
        }
        state->return_requested = true;
        return status;
    }
    if (strcmp(argv[0], "shift") == 0) {
        if (argc > 2) {
            stdio__printf("shell: shift: too many arguments\n");
            return 2;
        }
        long count = 1;
        if (argc == 2) {
            char *end = NULL;
            errno = 0;
            count = strtol(argv[1], &end, 10);
            if (errno != 0 || end == argv[1] || *end != '\0' || count < 0 || count > INT_MAX) {
                stdio__printf("shell: shift: numeric argument required\n");
                return 2;
            }
        }
        if (count == 0) return 0;
        if (count > state->positional_count) {
            stdio__printf("shell: shift: shift count out of range\n");
            return 1;
        }
        for (long i = 0; i < count; ++i) memory__free(state->positional[i]);
        int remaining = state->positional_count - (int)count;
        for (int i = 0; i < remaining; ++i) state->positional[i] = state->positional[i + (int)count];
        state->positional_count = remaining;
        return 0;
    }
    if (strcmp(argv[0], "read") == 0) return shell_builtins__read(state, argc, argv);
    if (strcmp(argv[0], "getopts") == 0) return shell_builtins__getopts(state, argc, argv);
    if (strcmp(argv[0], "local") == 0) return shell_builtins__local(state, argc, argv);
    if (strcmp(argv[0], "jobs") == 0) return shell_jobs__run(state, argc, argv);
    if (strcmp(argv[0], "wait") == 0) return shell_jobs__wait(state, argc, argv);
    if (strcmp(argv[0], "kill") == 0) return shell_jobs__kill(state, argc, argv);
    if (strcmp(argv[0], "fg") == 0) return shell_jobs__fg(state, argc, argv);
    if (strcmp(argv[0], "bg") == 0) return shell_jobs__bg(state, argc, argv);
    if (strcmp(argv[0], "disown") == 0) return shell_jobs__disown(state, argc, argv);
    if (strcmp(argv[0], "trap") == 0) return shell_builtins__trap(state, argc, argv);
    /* "time" is intercepted in shell_executor__dispatch() before it ever
     * reaches here (it needs to wrap the function/builtin/external dispatch
     * itself), so it's listed for documentation purposes only -- this branch
     * is otherwise unreachable for it. */
    stdio__printf(
        "Builtins: echo true false cd set unset export clear reset help exit test [ [[ break read time local jobs "
        "wait\n"
    );
    stdio__printf("Operators: ; && || and producer | text. Redirection: > >> < <<DELIM.\n");
    stdio__printf("Compound: if/elif/else/fi, for, while, ((...)) arithmetic, functions.\n");
    return 0;
}
