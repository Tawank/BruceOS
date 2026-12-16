#pragma once

#include "browser_document.h"

/* The website populates its JavaScript shell from this public catalog. */
#define BROWSER_STORE_FEED "https://brucedevices.github.io/App-Store-Data/releases/category-all.json"

#define BROWSER_STORE_LOGOS "https://brucedevices.github.io/App-Store-Data/repositories/"
#define BROWSER_STORE_ICON_SIZE 48

bool browser_store__url(const char *base, const char *slug, const char *suffix, char url[BROWSER_URL_MAX]);
void browser_store__download(const browser_link_t *link);
bool browser_store__logo_url(const char *slug, char url[BROWSER_URL_MAX]);

typedef struct browser_store browser_store_t;

bool browser_store__matches(const char *url);
browser_store_t *browser_store__create(browser_document_t *doc);
void browser_store__feed(browser_store_t *store, const char *data, size_t len);
void browser_store__finish(browser_store_t *store, int status);
void browser_store__destroy(browser_store_t *store);
