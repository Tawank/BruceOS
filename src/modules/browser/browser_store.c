#include "browser_store.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "core_sdk/memory.h"

/* Buffer one categories[].apps[] object at a time. The complete cJSON
 * tree for the catalog would exhaust internal RAM on smaller boards. */
struct browser_store {
    browser_document_t *doc;
    char category[BROWSER_ANCHOR_MAX];
    unsigned categories, apps;
    char record[4096];
    size_t used;
    char stack[12];
    size_t depth;
    bool quoted, escaped, recording, invalid;
};

bool browser_store__url(const char *base, const char *slug, const char *suffix, char url[BROWSER_URL_MAX]) {
    static const char hex[] = "0123456789ABCDEF";
    size_t n = strlen(base), tail = strlen(suffix) + 1;
    if (n + tail > BROWSER_URL_MAX) return false;
    memcpy(url, base, n);
    while (*slug) {
        size_t len = strcspn(slug, "/");
        if (!len || (len == 1 && *slug == '.') || (len == 2 && !memcmp(slug, "..", 2))) return false;
        for (size_t i = 0; i < len; ++i) {
            unsigned char c = *slug++;
            if (n + 3 + tail > BROWSER_URL_MAX) return false;
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                strchr("-._~", c)) url[n++] = c;
            else {
                url[n++] = '%';
                url[n++] = hex[c >> 4];
                url[n++] = hex[c & 15];
            }
        }
        if (!*slug) {
            memcpy(url + n, suffix, tail);
            return true;
        }
        url[n++] = *slug++;
    }
    return false;
}

bool browser_store__logo_url(const char *slug, char url[BROWSER_URL_MAX]) {
    return browser_store__url(BROWSER_STORE_LOGOS, slug, "/logo.png", url);
}

bool browser_store__matches(const char *url) {
    if (strncasecmp(url, "https://", 8) == 0) url += 8;
    else if (strncasecmp(url, "http://", 7) == 0) url += 7;
    else return false;
    static const char host[] = "bruce.computer";
    if (strncasecmp(url, host, sizeof(host) - 1) != 0) return false;
    url += sizeof(host) - 1;
    size_t len = strcspn(url, "?#");
    if (len && url[len - 1] == '/') --len;
    return len == strlen("/appstore") && memcmp(url, "/appstore", len) == 0;
}

browser_store_t *browser_store__create(browser_document_t *doc) {
    browser_store_t *store = memory__calloc(1, sizeof(*store));
    if (store) store->doc = doc;
    return store;
}

void browser_store__destroy(browser_store_t *store) { memory__free(store); }

static void browser_store__category(browser_store_t *store, const char *category) {
    browser_document_t *doc = store->doc;
    snprintf(store->category, sizeof(store->category), "%s", category);
    char id[24], target[BROWSER_URL_MAX];
    snprintf(id, sizeof(id), "category-%u", ++store->categories);
    int len = snprintf(target, sizeof(target), "%.*s#%s", (int)strcspn(doc->url, "#"), doc->url, id);
    if (len > 0 && (size_t)len < sizeof(target)) {
        doc->nav_group = BROWSER_NAV_ROOT;
        int link = browser_document__add_link(doc, target);
        browser_document__add_text(doc, category, strlen(category), 0, link, 0);
        doc->nav_group = 0;
    }
    browser_document__add_anchor(doc, id, strlen(id));
    browser_document__add_text(doc, category, strlen(category), 3, -1, 0);
    browser_document__add_break(doc, false);
}

static const char *browser_store__field(const cJSON *item, const char *key) {
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, key));
    return text ? text : "";
}

static void browser_store__app(browser_store_t *store) {
    browser_document_t *doc = store->doc;
    cJSON *app = cJSON_ParseWithLength(store->record, store->used);
    if (!app) {
        doc->truncated = true;
        return;
    }
    const char *name = browser_store__field(app, "name");
    const char *category = browser_store__field(app, "category");
    if (*name && *category && strlen(category) < sizeof(store->category)) {
        if (!store->apps) {
            browser_document__add_menu_button(doc);
            browser_document__add_landmark(doc, BROWSER_LANDMARK_MAIN);
        }
        if (strcmp(store->category, category) != 0) browser_store__category(store, category);
        browser_link_t link = {.is_info = true};
        snprintf(link.info.title, sizeof(link.info.title), "%s", name);
        snprintf(link.info.message, sizeof(link.info.message), "%s  v%s\n\n%s",
                 browser_store__field(app, "owner"), browser_store__field(app, "version"),
                 browser_store__field(app, "description"));
        const char *slug = browser_store__field(app, "slug");
        if (strlen(slug) < sizeof(link.info.slug)) strcpy(link.info.slug, slug);
        int index = browser_document__add_target(doc, &link);
        /* Release slugs include board or screen-size variants omitted from name. */
        const char *variant = strrchr(slug, '/');
        size_t prefix = strcspn(name, "(");
        const char *label = name;
        if (variant && prefix && strncmp(variant + 1, name, prefix) == 0 && strlen(variant + 1) > strlen(name))
            label = variant + 1;
        browser_item_style_t style = {.scale_half = 3};
        uint8_t style_index = browser_document__intern_style(doc, &style);
        browser_document__add_text(doc, label, strlen(label), 0, index, style_index);
        ++store->apps;
    }
    cJSON_Delete(app);
}

void browser_store__feed(browser_store_t *store, const char *data, size_t len) {
    for (size_t i = 0; i < len && !store->invalid; ++i) {
        char c = data[i];
        if (store->recording) {
            if (store->used < sizeof(store->record)) store->record[store->used++] = c;
            else {
                store->doc->truncated = true;
                store->recording = false;
            }
        }
        if (store->quoted) {
            if (store->escaped) store->escaped = false;
            else if (c == '\\') store->escaped = true;
            else if (c == '"') store->quoted = false;
        } else if (c == '"') {
            store->quoted = true;
        } else if (c == '{' || c == '[') {
            if (store->depth == sizeof(store->stack)) {
                store->invalid = true;
                return;
            }
            /* Only frame objects at the release depth. Nested file records
             * and braces in quoted descriptions belong to the same entry. */
            if (c == '{' && store->depth == 4 && memcmp(store->stack, "{[{[", 4) == 0) {
                store->recording = true;
                store->record[0] = c;
                store->used = 1;
            }
            store->stack[store->depth++] = c;
        } else if (c == '}' || c == ']') {
            if (!store->depth || store->stack[--store->depth] != (c == '}' ? '{' : '[')) {
                store->invalid = true;
                return;
            }
            if (store->recording && store->depth == 4) {
                browser_store__app(store);
                store->recording = false;
            }
        }
    }
}

void browser_store__finish(browser_store_t *store, int status) {
    browser_document_t *doc = store->doc;
    char title[BROWSER_TITLE_MAX];
    snprintf(title, sizeof(title), "App Store (%u)", store->apps);
    browser_document__set_title(doc, title, strlen(title));
    if (store->depth || store->invalid || store->quoted) doc->truncated = true;
    if (!store->apps) {
        const char *msg = status >= 400 || doc->truncated ? "Could not read the app catalog. Try Reload."
                                                         : "No apps found. Try Reload.";
        browser_document__add_text(doc, msg, strlen(msg), 0, -1, 0);
    }
}
