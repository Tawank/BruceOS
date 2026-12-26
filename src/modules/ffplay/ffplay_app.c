#include "ffplay_app.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "core_sdk/args.h"
#include "core_sdk/audio.h"
#include "core_sdk/environment.h"
#include "core_sdk/process.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/storage.h"

/* Resolves `path` against $PWD the same way the shell's own builtins do,
 * since ffplay runs as a plain external command with no path-resolution
 * help from the caller. Duplicated in miniature rather than shared with
 * bnu's own bnu__resolve_path(): that helper is bnu-internal and this
 * module intentionally doesn't depend on bnu. */
static bool ffplay__resolve_path(const char *path, char *out_path) {
    char combined[BRUCE_STORAGE_PATH_MAX * 2];
    const char *pwd = environment__get("PWD");
    if (pwd == NULL || pwd[0] != '/') pwd = "/";
    if (path == NULL || path[0] == '\0') path = pwd;
    int written = path[0] == '/' ? snprintf(combined, sizeof(combined), "%s", path)
                                  : snprintf(
                                        combined, sizeof(combined), "%s%s%s", pwd,
                                        strcmp(pwd, "/") == 0 ? "" : "/", path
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

int ffplay_app_main(int argc, char **argv) {
    ArgParser *parser = ap_new_parser();
    if (parser == NULL) return BRUCE_ERR_NO_MEMORY;
    ap_set_helptext(parser, "Play a local 8- or 16-bit PCM WAV file.");
    ap_add_required_arg(parser, "file", "WAV file to play");
    if (!ap_parse(parser, argc, argv)) {
        ap_status_t status = ap_get_status(parser);
        ap_free(parser);
        if (status == AP_STATUS_HELP) return BRUCE_OK;
        return status == AP_STATUS_NO_MEMORY ? BRUCE_ERR_NO_MEMORY : BRUCE_ERR_INVALID_ARGUMENT;
    }

    const char *target = ap_get_arg(parser, "file");
    char path[BRUCE_STORAGE_PATH_MAX];
    if (!ffplay__resolve_path(target, path)) {
        stdio__printf("ffplay: %s: path too long\n", target);
        ap_free(parser);
        return BRUCE_ERR_INVALID_ARGUMENT;
    }

    bruce_result_t played = audio__file_play(path);
    if (played != BRUCE_OK) {
        stdio__printf(
            "ffplay: %s: %s\n", target,
            played == BRUCE_ERR_UNSUPPORTED ? "unsupported file (only 8- or 16-bit PCM .wav is supported)"
                                             : "could not be played"
        );
        ap_free(parser);
        return 1;
    }
    ap_free(parser);

    /* Playback starts in the background. Keep this command alive until the
     * track ends so it can stop the playback if interrupted. */
    while (audio__file_is_playing() || audio__file_is_open()) {
        if (process__current_signal() != 0) {
            (void)audio__file_stop();
            break;
        }
        if (runtime__sleep(100u) != BRUCE_OK && process__current_signal() == 0) break;
    }
    return 0;
}
