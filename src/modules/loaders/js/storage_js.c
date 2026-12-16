#include "storage_js.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/memory.h"
#include "core_sdk/storage.h"
#include "native_helpers_js.h"

#define STORAGE_JS_SD_ROOT "/sdcard"

/*
 * Resolves a Bruce firmware API path argument, "path" or { fs: "sd" | "littlefs", path },
 * into `out`. A plain path is on the SD card when it exists there, else on
 * LittleFS, as in the Bruce firmware. `sd_hint` puts a plain path on the SD card
 * regardless (rename's destination follows its source). Strings are copied
 * out at once: mquickjs's GC moves them.
 */
bool storage_js_path(JSContext *ctx, JSValue arg, bool sd_hint, char *out) {
    JSCStringBuf buf;
    int fs = 0; /* 0 = plain path, 1 = SD, 2 = LittleFS */
    if (JS_IsObject(ctx, arg)) {
        JSValue fs_val = JS_GetPropertyStr(ctx, arg, "fs");
        const char *name = JS_IsString(ctx, fs_val) ? JS_ToCString(ctx, fs_val, &buf) : NULL;
        if (name != NULL) fs = strcmp(name, "sd") == 0 ? 1 : strcmp(name, "littlefs") == 0 ? 2 : 0;
        arg = JS_GetPropertyStr(ctx, arg, "path");
    }
    const char *path = JS_IsString(ctx, arg) ? JS_ToCString(ctx, arg, &buf) : NULL;
    if (path == NULL) return false;

    bool as_is = fs == 2 || strncmp(path, STORAGE_JS_SD_ROOT "/", sizeof(STORAGE_JS_SD_ROOT)) == 0;
    int n = snprintf(
        out, BRUCE_STORAGE_PATH_MAX, "%s%s%s", as_is ? "" : STORAGE_JS_SD_ROOT, path[0] == '/' ? "" : "/", path
    );
    if (n <= 0 || n >= BRUCE_STORAGE_PATH_MAX) return false;
    if (n > 1 && out[n - 1] == '/') out[n - 1] = '\0';
    if (as_is || fs == 1 || sd_hint) return true;

    bool exists = false;
    if (storage__exists(out, &exists) == BRUCE_OK && exists) return true;
    memmove(out, out + sizeof(STORAGE_JS_SD_ROOT) - 1, strlen(out) - sizeof(STORAGE_JS_SD_ROOT) + 2);
    if (out[0] == '\0') strcpy(out, "/");
    return true;
}

static JSValue storage_js_bad_path(JSContext *ctx) { return JS_ThrowTypeError(ctx, "storage: bad path"); }

JSValue native_storageReaddir(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    (void)this_val;
    char path[BRUCE_STORAGE_PATH_MAX];
    if (argc < 1 || !storage_js_path(ctx, argv[0], false, path)) return storage_js_bad_path(ctx);
    bool with_types = false;
    if (js_native_arg_is_object(ctx, argc, argv, 1)) {
        with_types = JS_ToBool(ctx, JS_GetPropertyStr(ctx, argv[1], "withFileTypes"));
    }

    size_t count = 0;
    bruce_storage_entry_t *entries = NULL;
    bruce_result_t result = storage__list(path, NULL, 0, &count);
    if (result == BRUCE_OK && count > 0) {
        entries = memory__malloc(count * sizeof(*entries));
        if (entries == NULL) return JS_ThrowOutOfMemory(ctx);
        size_t listed = 0;
        result = storage__list(path, entries, count, &listed);
        if (listed < count) count = listed;
    }
    if (result != BRUCE_OK) {
        memory__free(entries);
        return JS_ThrowTypeError(ctx, "storage.readdir: Directory does not exist: %s", path);
    }

    JSValue arr = JS_NewArray(ctx, 0);
    for (size_t i = 0; i < count; ++i) {
        JSValue item = JS_NewString(ctx, entries[i].name);
        if (with_types) {
            bool dir = entries[i].type == BRUCE_STORAGE_ENTRY_DIRECTORY;
            JSValue obj = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, obj, "name", item);
            JS_SetPropertyStr(ctx, obj, "size", JS_NewInt32(ctx, dir ? 0 : (int)entries[i].size));
            JS_SetPropertyStr(ctx, obj, "isDirectory", JS_NewBool(dir));
            item = obj;
        }
        JS_SetPropertyUint32(ctx, arr, (uint32_t)i, item);
    }
    memory__free(entries);
    return arr;
}

JSValue native_storageRead(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    (void)this_val;
    char path[BRUCE_STORAGE_PATH_MAX];
    if (argc < 1 || !storage_js_path(ctx, argv[0], false, path)) return storage_js_bad_path(ctx);
    bool binary = js_native_arg_bool(ctx, argc, argv, 1, false);

    bruce_file_id_t file;
    if (storage__open(path, BRUCE_STORAGE_OPEN_READ, &file) != BRUCE_OK) {
        return JS_ThrowTypeError(ctx, "storage.read: File: %s does not exist", path);
    }
    uint64_t size = 0;
    char *data = NULL;
    size_t got = 0;
    bool ok = storage__seek(file, 0, SEEK_END, &size) == BRUCE_OK && size < 0x7FFFFFFF &&
              storage__seek(file, 0, SEEK_SET, NULL) == BRUCE_OK &&
              (data = memory__malloc((size_t)size + 1)) != NULL;
    while (ok && got < size) {
        size_t n = 0;
        ok = storage__read(file, data + got, (size_t)size - got, &n) == BRUCE_OK && n > 0;
        got += n;
    }
    storage__close(file);

    JSValue ret = !ok ? JS_ThrowTypeError(ctx, "storage.read: Could not read file: %s", path)
                  : binary ? JS_NewUint8ArrayCopy(ctx, (const uint8_t *)data, got)
                           : JS_NewStringLen(ctx, data, got);
    memory__free(data);
    return ret;
}

/* Appends `data` to `path`, or replaces the file when `truncate`. */
static bool storage_js_write_file(const char *path, bool truncate, const void *data, size_t size) {
    uint32_t flags = BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE |
                     (truncate ? BRUCE_STORAGE_OPEN_TRUNCATE : BRUCE_STORAGE_OPEN_APPEND);
    bruce_file_id_t file;
    if (storage__open(path, flags, &file) != BRUCE_OK) return false;
    size_t written = 0;
    bool ok = size == 0 || (storage__write(file, data, size, &written) == BRUCE_OK && written == size);
    return storage__close(file) == BRUCE_OK && ok;
}

/* The Bruce firmware API appends unless the mode starts with 'w'. */
static bool storage_js_truncate_mode(JSContext *ctx, JSValue mode) {
    JSCStringBuf buf;
    const char *s = JS_IsString(ctx, mode) ? JS_ToCString(ctx, mode, &buf) : NULL;
    return s != NULL && s[0] == 'w';
}

bool storage_js_save(JSContext *ctx, JSValue save, const void *data, size_t size) {
    char path[BRUCE_STORAGE_PATH_MAX];
    if (!storage_js_path(ctx, save, false, path)) return false;
    bool truncate = JS_IsObject(ctx, save) && storage_js_truncate_mode(ctx, JS_GetPropertyStr(ctx, save, "mode"));
    return storage_js_write_file(path, truncate, data, size);
}

JSValue native_storageWrite(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    (void)this_val;
    char path[BRUCE_STORAGE_PATH_MAX];
    if (argc < 2 || !storage_js_path(ctx, argv[0], false, path)) return storage_js_bad_path(ctx);
    /* The Bruce firmware API's position argument has no effect (append always writes at the
     * end, write truncates), so it is not read. */
    bool truncate = argc > 2 && storage_js_truncate_mode(ctx, argv[2]);

    /* No JS allocation between taking the data pointer and writing it. */
    JSCStringBuf buf;
    size_t size = 0;
    const char *data = JS_IsString(ctx, argv[1])     ? JS_ToCStringLen(ctx, &size, argv[1], &buf)
                       : JS_IsTypedArray(ctx, argv[1]) ? JS_GetTypedArrayBuffer(ctx, &size, argv[1])
                                                       : NULL;
    if (data == NULL) return JS_ThrowTypeError(ctx, "storage.write: string or Uint8Array required");
    return JS_NewBool(storage_js_write_file(path, truncate, data, size));
}

JSValue native_storageRename(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    (void)this_val;
    char from[BRUCE_STORAGE_PATH_MAX];
    char to[BRUCE_STORAGE_PATH_MAX];
    if (argc < 2 || !storage_js_path(ctx, argv[0], false, from)) return storage_js_bad_path(ctx);
    bool sd = strncmp(from, STORAGE_JS_SD_ROOT "/", sizeof(STORAGE_JS_SD_ROOT)) == 0;
    if (!storage_js_path(ctx, argv[1], sd, to)) return storage_js_bad_path(ctx);
    return JS_NewBool(storage__rename(from, to) == BRUCE_OK);
}

/* remove() throws for a missing path, rmdir() returns false, as in the Bruce firmware. */
static JSValue storage_js_remove(JSContext *ctx, int argc, JSValue *argv, bool throw_missing) {
    char path[BRUCE_STORAGE_PATH_MAX];
    if (argc < 1 || !storage_js_path(ctx, argv[0], false, path)) return storage_js_bad_path(ctx);
    bruce_result_t result = storage__remove(path);
    if (throw_missing && result == BRUCE_ERR_NOT_FOUND) {
        return JS_ThrowTypeError(ctx, "storage.remove: File: %s does not exist", path);
    }
    return JS_NewBool(result == BRUCE_OK);
}

JSValue native_storageRemove(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    (void)this_val;
    return storage_js_remove(ctx, argc, argv, true);
}

JSValue native_storageRmdir(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    (void)this_val;
    return storage_js_remove(ctx, argc, argv, false);
}

JSValue native_storageMkdir(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    (void)this_val;
    char path[BRUCE_STORAGE_PATH_MAX];
    if (argc < 1 || !storage_js_path(ctx, argv[0], false, path)) return storage_js_bad_path(ctx);
    return JS_NewBool(storage__mkdir(path) == BRUCE_OK);
}

/* { total, used, free } in KiB; zeros when the volume is missing, as in the Bruce firmware. */
static JSValue storage_js_space(JSContext *ctx, const char *volume) {
    size_t total = 0;
    size_t used = 0;
    if (storage__get_usage(volume, &total, &used) != BRUCE_OK) total = used = 0;
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "total", JS_NewUint32(ctx, (uint32_t)(total / 1024)));
    JS_SetPropertyStr(ctx, obj, "used", JS_NewUint32(ctx, (uint32_t)(used / 1024)));
    JS_SetPropertyStr(ctx, obj, "free", JS_NewUint32(ctx, (uint32_t)(total / 1024 - used / 1024)));
    return obj;
}

JSValue native_storageSpaceLittleFS(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    (void)this_val;
    (void)argc;
    (void)argv;
    return storage_js_space(ctx, "/");
}

JSValue native_storageSpaceSDCard(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv) {
    (void)this_val;
    (void)argc;
    (void)argv;
    return storage_js_space(ctx, STORAGE_JS_SD_ROOT);
}
