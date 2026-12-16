#include "browser_store.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "core_sdk/archive.h"
#include "core_sdk/dialog.h"
#include "core_sdk/http.h"
#include "core_sdk/memory.h"
#include "core_sdk/notification.h"
#include "core_sdk/storage.h"

#define DOWNLOAD_DIR "/Downloads"
#define MAX_FILES 64

typedef struct {
    bruce_http_job_id_t job;
    bruce_http_response_t *metadata;
    bruce_file_id_t file;
    int status;
    size_t written;
    char buffer[1024];
} transfer_t;

static bruce_result_t download__poll(void *context, bool *complete) {
    transfer_t *t = context;
    *complete = false;
    if (t->metadata) {
        bruce_result_t r = http__request_poll(t->job, t->metadata);
        if (r == BRUCE_ERR_BUSY) return BRUCE_OK;
        t->status = t->metadata->status_code;
        *complete = true;
        return r;
    }
    for (int i = 0; i < 8; ++i) {
        size_t n = 0, written = 0;
        bruce_result_t r = http__request_read(t->job, t->buffer, sizeof(t->buffer), &n, &t->status);
        if (r == BRUCE_ERR_BUSY) return BRUCE_OK;
        if (r != BRUCE_OK) return r;
        if (!n) {
            *complete = true;
            return t->written ? BRUCE_OK : BRUCE_ERR_IO;
        }
        if (t->status != 200) return BRUCE_ERR_IO;
        r = storage__write(t->file, t->buffer, n, &written);
        if (r != BRUCE_OK) return r;
        if (written != n) return BRUCE_ERR_IO;
        t->written += n;
    }
    return BRUCE_OK;
}

static bruce_result_t download__fetch(transfer_t *t, const char *url, const char *label) {
    bruce_http_request_t request = {
        .method = "GET", .url = url, .stream = !t->metadata,
        .max_response_bytes = t->metadata ? 8192 : 16u * 1024 * 1024,
    };
    t->status = 0;
    t->written = 0;
    bruce_result_t r = http__request_start(&request, &t->job);
    if (r != BRUCE_OK) return r;
    bool complete = false;
    bruce_dialog_options_t options = {
        .poll = download__poll, .poll_context = t, .poll_interval_ms = 25, .out_poll_complete = &complete,
    };
    bruce_dialog_choice_t cancel = {.label = "Cancel", .icon_name = "close"};
    size_t selected = 0;
    r = dialog__choice_ex("Downloading", label, &cancel, 1, &selected, &options);
    if (!complete) http__request_cancel(t->job);
    if (r != BRUCE_OK) return r;
    if (!complete) return BRUCE_ERR_CANCELLED;
    return t->status == 200 ? BRUCE_OK : BRUCE_ERR_IO;
}

static const char *field(const cJSON *item, const char *key) {
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, key));
    return s ? s : "";
}

static bool safe_name(const char *s) {
    size_t n = strlen(s);
    return n && n < BRUCE_STORAGE_PATH_MAX && *s != '.' && s[n-1] != '.' && s[n-1] != ' ' &&
           !strpbrk(s, "/\\:*?\"<>|\r\n\t");
}

static bruce_result_t unused_path(const char *path) {
    bool exists = false;
    bruce_result_t r = storage__exists(path, &exists);
    return r == BRUCE_OK && exists ? BRUCE_ERR_ALREADY_EXISTS : r;
}

/* Stage only files from this request. A cancelled transfer never publishes a partial app. */
static bruce_result_t download__files(transfer_t *t, const cJSON *app, char *dest) {
    const cJSON *files = cJSON_GetObjectItemCaseSensitive(app, "files");
    int count = cJSON_GetArraySize(files);
    const char *owner = field(app, "owner"), *repo = field(app, "repo"), *commit = field(app, "commit");
    if (!cJSON_IsArray(files) || count < 1 || count > MAX_FILES || !safe_name(owner) || !safe_name(repo) ||
        strlen(commit) != 40 || strspn(commit, "0123456789abcdefABCDEF") != 40) return BRUCE_ERR_MANIFEST_INVALID;
    const char *dir = field(app, "path");
    dir += strspn(dir, "/");
    size_t len = strlen(dir);
    while (len && dir[len - 1] == '/') --len;
    bruce_result_t r = storage__mkdir(DOWNLOAD_DIR);
    if (r != BRUCE_OK) return r;
    char stage[20];
    for (int id = 0; id < 100; ++id) {
        snprintf(stage, sizeof(stage), DOWNLOAD_DIR "/.app%02d", id);
        r = unused_path(stage);
        if (r != BRUCE_ERR_ALREADY_EXISTS) break;
    }
    if (r != BRUCE_OK) return r;
    r = storage__mkdir(stage);
    if (r != BRUCE_OK) return r;
    char *paths[MAX_FILES] = {0};
    int created = 0;
    for (int i = 0; i < count; ++i) {
        const cJSON *item = cJSON_GetArrayItem(files, i);
        const char *src = cJSON_IsString(item) ? item->valuestring : field(item, "source");
        src += strspn(src, "/");
        const char *name = field(item, "destination");
        if (!*name) name = strrchr(src, '/') ? strrchr(src, '/') + 1 : src;
        char raw[BROWSER_URL_MAX], url[BROWSER_URL_MAX];
        int n = snprintf(raw, sizeof(raw), "%s/%s/%s/%.*s%s%s", owner, repo, commit, (int)len, dir,
                         len ? "/" : "", src);
        if (!safe_name(name) || strlen(stage) + strlen(name) + 2 > BRUCE_STORAGE_PATH_MAX ||
            n < 0 || (size_t)n >= sizeof(raw) ||
            !browser_store__url("https://raw.githubusercontent.com/", raw, "", url)) {
            r = BRUCE_ERR_INVALID_PATH;
            break;
        }
        if (!i) {
            char zip[BRUCE_STORAGE_NAME_MAX];
            if (count > 1) {
                n = snprintf(zip, sizeof(zip), "%s_v%s.zip", field(app, "name"), field(app, "version"));
                if (n < 0 || (size_t)n >= sizeof(zip) || !safe_name(zip)) { r = BRUCE_ERR_INVALID_PATH; break; }
            }
            snprintf(dest, BRUCE_STORAGE_PATH_MAX, DOWNLOAD_DIR "/%s", count > 1 ? zip : name);
            r = unused_path(dest);
            if (r != BRUCE_OK) break;
        }
        size_t cap = strlen(stage) + strlen(name) + 2;
        paths[i] = memory__malloc(cap);
        if (!paths[i]) { r = BRUCE_ERR_NO_MEMORY; break; }
        snprintf(paths[i], cap, "%s/%s", stage, name);
        r = unused_path(paths[i]);
        if (r != BRUCE_OK) break;
        r = storage__open(paths[i], BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE, &t->file);
        if (r != BRUCE_OK) break;
        ++created;
        char label[128];
        snprintf(label, sizeof(label), "%d/%d  %.110s", i + 1, count, name);
        r = download__fetch(t, url, label);
        bruce_result_t closed = storage__close(t->file);
        if (r == BRUCE_OK) r = closed;
        if (r != BRUCE_OK) break;
    }
    if (r == BRUCE_OK) {
        if (count == 1) {
            r = storage__rename(paths[0], dest);
            if (r == BRUCE_OK) created = 0;
        } else {
            dialog__message_show(BRUCE_DIALOG_INFO, "Creating ZIP", dest);
            r = archive__zip_create(dest, (const char *const *)paths, count, 0);
        }
    }
    for (int i = 0; i < count; ++i) {
        if (i < created) storage__remove(paths[i]);
        memory__free(paths[i]);
    }
    storage__remove(stage);
    return r;
}

void browser_store__download(const browser_link_t *link) {
    char url[BROWSER_URL_MAX], dest[BRUCE_STORAGE_PATH_MAX];
    if (!browser_store__url(BROWSER_STORE_LOGOS, link->info.slug, "/metadata.json", url)) {
        notification__push("Invalid App Store address", 4000);
        return;
    }
    transfer_t *t = memory__calloc(1, sizeof(*t));
    if (!t) { notification__push("Not enough memory", 4000); return; }
    bruce_http_response_t response = {0};
    t->metadata = &response;
    bruce_result_t r = download__fetch(t, url, link->info.title);
    cJSON *app = r == BRUCE_OK && response.body ? cJSON_ParseWithLength(response.body, response.body_len) : NULL;
    http__response_free(&response);
    t->metadata = NULL;
    if (r == BRUCE_OK) {
        char meta[128];
        int n = snprintf(meta, sizeof(meta), "%s  v%s\n", field(app, "owner"), field(app, "version"));
        if (!app || strcmp(field(app, "name"), link->info.title) || n < 0 || (size_t)n >= sizeof(meta) ||
            strncmp(meta, link->info.message, n)) r = BRUCE_ERR_MANIFEST_INVALID;
        else r = download__files(t, app, dest);
    }
    cJSON_Delete(app);
    char message[240];
    if (r == BRUCE_OK) snprintf(message, sizeof(message), "Saved %s", dest);
    else if (r == BRUCE_ERR_CANCELLED) snprintf(message, sizeof(message), "Download cancelled");
    else if (t->status >= 400) snprintf(message, sizeof(message), "Download failed (HTTP %d)", t->status);
    else snprintf(message, sizeof(message), "Download failed: %s", result__to_string(r));
    notification__push(message, 4000);
    memory__free(t);
}
