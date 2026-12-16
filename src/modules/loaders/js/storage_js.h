#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "mquickjs.h"

/*
 * Resolves a Bruce firmware API path argument, "path" or { fs: "sd" | "littlefs", path },
 * into `out` (BRUCE_STORAGE_PATH_MAX bytes). A plain path is on the SD card
 * when it exists there, else on LittleFS. `sd_hint` puts a plain path on the
 * SD card regardless.
 */
bool storage_js_path(JSContext *ctx, JSValue arg, bool sd_hint, char *out);

/* Writes `data` to a Bruce firmware API save target: a path, or { fs, path, mode }. */
bool storage_js_save(JSContext *ctx, JSValue save, const void *data, size_t size);

JSValue native_storageReaddir(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_storageRead(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_storageWrite(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_storageRename(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_storageRemove(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_storageMkdir(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_storageRmdir(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_storageSpaceLittleFS(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
JSValue native_storageSpaceSDCard(JSContext *ctx, JSValue *this_val, int argc, JSValue *argv);
