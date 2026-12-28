#include "browser_document.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "core_sdk/memory.h"

#define BROWSER_INITIAL_TEXT_CAP 1024u
#define BROWSER_INITIAL_ITEM_CAP 64u
#define BROWSER_INITIAL_LINK_CAP 16u
#define BROWSER_INITIAL_IMAGE_CAP 8u
#define BROWSER_INITIAL_ANCHOR_CAP 8u
#define BROWSER_INITIAL_STYLE_CAP 8u

bruce_result_t browser_document__create(browser_document_t **out_doc) {
    if (out_doc == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    browser_document_t *doc = memory__malloc(sizeof(*doc));
    if (doc == NULL) return BRUCE_ERR_NO_MEMORY;
    /* Zeroing leaves text_pool/links (and their _cap fields) NULL/0 -- both
     * are allocated lazily, on the first add_text()/add_link() call, rather
     * than up front here, so a page with no text or no links never touches
     * the external allocator at all. */
    memset(doc, 0, sizeof(*doc));

    doc->items = memory__malloc(BROWSER_INITIAL_ITEM_CAP * sizeof(*doc->items));
    if (doc->items == NULL) {
        browser_document__destroy(doc);
        return BRUCE_ERR_NO_MEMORY;
    }
    doc->item_cap = BROWSER_INITIAL_ITEM_CAP;
    bruce_memory_stats_t stats = {0};
    bool psram = memory__get_stats(&stats) == BRUCE_OK && stats.psram_total > 0;
    bool external = psram || stats.swap_total > 0;
    doc->item_max = psram ? BROWSER_MAX_ITEMS_PSRAM : external ? BROWSER_MAX_ITEMS : 512u;
    doc->link_max = psram ? BROWSER_MAX_LINKS_PSRAM : external ? BROWSER_MAX_LINKS : 64u;
    doc->text_pool_max = external ? BROWSER_MAX_TEXT_BYTES : 16u * 1024u;
    doc->styles = memory__calloc(BROWSER_INITIAL_STYLE_CAP, sizeof(*doc->styles));
    if (doc->styles == NULL) {
        browser_document__destroy(doc);
        return BRUCE_ERR_NO_MEMORY;
    }
    doc->style_cap = BROWSER_INITIAL_STYLE_CAP;
    doc->style_count = 1; /* styles[0]: the default look. */
    doc->main_item_index = -1;
    doc->article_item_index = -1;
    doc->nav_item_index = -1;
    doc->menu_link = -1;
    doc->nav_group = 0;
    doc->nav_last = BROWSER_NAV_ROOT;
    doc->logo_image = -1;
    doc->footer_item_index = -1;
    *out_doc = doc;
    return BRUCE_OK;
}

void browser_document__destroy(browser_document_t *doc) {
    if (doc == NULL) return;
    if (doc->text_pool != NULL) (void)memory__external_free(doc->text_pool);
    if (doc->links != NULL) (void)memory__external_free(doc->links);
    if (doc->images != NULL) (void)memory__external_free(doc->images);
    if (doc->anchors != NULL) (void)memory__external_free(doc->anchors);
    if (doc->items_external) (void)memory__external_free(doc->items);
    else memory__free(doc->items);
    memory__free(doc->styles);
    memory__free(doc);
}

/* Grows an external (PSRAM/swap, or internal RAM only as a last resort --
 * see memory__external_malloc()) allocation to hold at least `used + extra`
 * bytes, migrating the `used` bytes already written across. External
 * allocations can't be resized in place, so -- exactly like
 * core/http/http.c's own http__external_body_reserve() -- each growth step
 * allocates a new, bigger one and copies the old one across. A no-op
 * returning true when the existing allocation already fits. */
bool browser_ext__reserve(
    const void **data, size_t *capacity, size_t used, size_t extra, size_t initial, size_t hard_max
) {
    size_t required = used + extra;
    if (required <= *capacity) return true;
    if (required > hard_max) return false;

    size_t new_capacity = *capacity == 0 ? initial : *capacity;
    while (new_capacity < required) {
        new_capacity = new_capacity > hard_max / 2 ? hard_max : new_capacity * 2;
    }
    const void *grown = memory__external_malloc(new_capacity);
    if (grown == NULL) return false;
    if (used > 0 && memory__external_memcpy(grown, 0, *data, used) != BRUCE_OK) {
        (void)memory__external_free(grown);
        return false;
    }
    if (*data != NULL) (void)memory__external_free(*data);
    *data = grown;
    *capacity = new_capacity;
    return true;
}

void browser_document__reset(browser_document_t *doc) {
    if (doc == NULL) return;
    doc->text_pool_len = 0;
    doc->item_count = 0;
    doc->link_count = 0;
    doc->image_count = 0;
    doc->anchor_count = 0;
    doc->style_count = 1;
    doc->block_count = 0;
    doc->has_page_background = false;
    doc->main_item_index = -1;
    doc->article_item_index = -1;
    doc->nav_item_index = -1;
    doc->menu_link = -1;
    doc->nav_group = 0;
    doc->nav_last = BROWSER_NAV_ROOT;
    doc->logo_image = -1;
    doc->footer_item_index = -1;
    doc->title[0] = '\0';
    doc->url[0] = '\0';
    doc->truncated = false;
}

void browser_document__set_url(browser_document_t *doc, const char *url) {
    if (doc == NULL || url == NULL) return;
    snprintf(doc->url, sizeof(doc->url), "%s", url);
}

void browser_document__set_title(browser_document_t *doc, const char *title, size_t len) {
    if (doc == NULL || title == NULL) return;
    if (len >= sizeof(doc->title)) len = sizeof(doc->title) - 1u;
    memcpy(doc->title, title, len);
    doc->title[len] = '\0';
}

/* Doubles `*cap` (up to `hard_max`) and grows `*array` (whose elements are
 * `elem_size` bytes) to match. Returns false, leaving everything unchanged,
 * when already at `hard_max` or on allocation failure. */
static bool browser_document__grow(void **array, size_t *cap, size_t elem_size, size_t hard_max) {
    if (*cap >= hard_max) return false;
    size_t next_cap = *cap * 2u;
    if (next_cap > hard_max) next_cap = hard_max;
    void *grown = memory__realloc(*array, next_cap * elem_size);
    if (grown == NULL) return false;
    *array = grown;
    *cap = next_cap;
    return true;
}

/* Grows the items past BROWSER_MAX_ITEMS, on a board with PSRAM: moved there,
 * as so many would take too much internal RAM. */
static bool browser_document__grow_items_external(browser_document_t *doc) {
    if (doc->item_cap >= doc->item_max) return false;
    size_t next_cap = doc->item_cap * 2u;
    if (next_cap > doc->item_max) next_cap = doc->item_max;
    /* Writable PSRAM: items are written in place through ordinary pointers. */
    browser_item_t *grown = (browser_item_t *)memory__external_malloc_writable(next_cap * sizeof(*doc->items));
    if (grown == NULL) return false;
    memcpy(grown, doc->items, doc->item_count * sizeof(*doc->items));
    if (doc->items_external) (void)memory__external_free(doc->items);
    else memory__free(doc->items);
    doc->items = grown;
    doc->item_cap = next_cap;
    doc->items_external = true;
    return true;
}

static browser_item_t *browser_document__new_item(browser_document_t *doc) {
    if (doc->item_count >= doc->item_cap && doc->item_cap >= BROWSER_MAX_ITEMS &&
        !browser_document__grow_items_external(doc)) {
        doc->truncated = true;
        return NULL;
    }
    size_t internal_max = doc->item_max < BROWSER_MAX_ITEMS ? doc->item_max : BROWSER_MAX_ITEMS;
    if (doc->item_count >= doc->item_cap &&
        !browser_document__grow((void **)&doc->items, &doc->item_cap, sizeof(*doc->items), internal_max)) {
        doc->truncated = true;
        return NULL;
    }
    if (doc->item_count >= doc->item_cap) {
        doc->truncated = true;
        return NULL;
    }
    browser_item_t *item = &doc->items[doc->item_count++];
    *item = (browser_item_t){
        .kind = BROWSER_ITEM_TEXT, .link_index = -1, .image_index = -1, .nav_group = doc->nav_group
    };
    return item;
}

void browser_document__shrink_to_fit(browser_document_t *doc) {
    if (doc == NULL || doc->item_count == 0 || doc->item_count >= doc->item_cap || doc->items_external) return;
    browser_item_t *shrunk = memory__realloc(doc->items, doc->item_count * sizeof(*doc->items));
    if (shrunk == NULL) return; /* Shrinking realloc failing is harmless; keep the larger buffer. */
    doc->items = shrunk;
    doc->item_cap = doc->item_count;
}

/* Nav widgets commonly repeat a section's text immediately -- once as a
 * collapsible toggle, once more as the <a> it toggles or as a nested <nav>'s
 * own title label -- with nothing but link/landmark events (no line break)
 * in between; mkdocs-material's sidebar (see modules/browser's own use of
 * this) does this throughout. Folds an exact repeat of the item immediately
 * before `doc`'s next item -- allowing one intervening break, since a
 * landmark/heading start forces one of those before its own text -- into
 * that same item instead of appending a second, visually-identical one.
 * Comparison ignores a single trailing space on either side (a whitespace-
 * collapse artifact of how the two runs happened to be split, not meaningful
 * content). Returns the index to (re)write the item at, and updates
 * `*heading_level`/`*link_index` to carry over the dropped copy's, in case it
 * had one this copy lacks (e.g. the label came first, the link second). */
static size_t browser_document__fold_repeated_text(
    browser_document_t *doc, const char *text, size_t len, int *heading_level, int *link_index
) {
    size_t fold_at = doc->item_count;
    if (doc->item_count == 0) return fold_at;

    size_t idx = doc->item_count - 1;
    browser_item_kind_t kind = (browser_item_kind_t)doc->items[idx].kind;
    if ((kind == BROWSER_ITEM_LINE_BREAK || kind == BROWSER_ITEM_PARAGRAPH_BREAK) && idx > 0) idx--;
    if (doc->items[idx].kind != BROWSER_ITEM_TEXT) return fold_at;

    const browser_item_t *prev_item = &doc->items[idx];
    if (prev_item->nav_group != doc->nav_group) return fold_at;
    /* Separate catalog entries can share a name but have different details. */
    if (*link_index >= 0 && (size_t)*link_index < doc->link_count && doc->links[*link_index].is_info)
        return fold_at;
    const char *prev = doc->text_pool + prev_item->text_offset;
    size_t prev_len = prev_item->text_len;
    size_t new_len = len;
    if (prev_len > 0 && prev[prev_len - 1] == ' ') prev_len--;
    if (new_len > 0 && text[new_len - 1] == ' ') new_len--;
    if (prev_len != new_len || (new_len > 0 && memcmp(prev, text, new_len) != 0)) return fold_at;

    if (*link_index < 0) *link_index = prev_item->link_index;
    if (*heading_level == 0) *heading_level = prev_item->heading_level;
    return idx;
}

/* Companion to the landmark-retargeting in browser_document__add_text(): an
 * <a id="..">/<h2 id="..">/etc. anchor pins its item_index the same way a
 * landmark does (see browser_document__add_anchor()), so it's just as
 * vulnerable to a fold rewinding item_count out from under it -- a TOC link
 * whose target heading repeats the TOC entry's own text is the common case
 * (e.g. Wikipedia-style "On this page" sidebars). Retargets every trailing
 * anchor pinned to `old_item_count` to `doc->item_count` (the folded item),
 * mirroring the landmark fix one item_index at a time since anchors[] is
 * external-memory storage rather than a field that can be reassigned in
 * place. Trailing anchors are checked back-to-front and stop at the first
 * non-matching one, since only anchors recorded at this exact call's landmark
 * open point could have been orphaned by it. */
static void browser_document__retarget_anchors(browser_document_t *doc, size_t old_item_count) {
    for (size_t i = doc->anchor_count; i > 0; --i) {
        browser_anchor_t anchor = doc->anchors[i - 1];
        if (anchor.item_index != old_item_count) break;
        anchor.item_index = (uint16_t)doc->item_count;
        (void)memory__external_memcpy(doc->anchors, (i - 1) * sizeof(anchor), &anchor, sizeof(anchor));
    }
}

void browser_document__add_text(
    browser_document_t *doc, const char *text, size_t len, int heading_level, int link_index, uint8_t style
) {
    if (doc == NULL || text == NULL || len == 0) return;
    size_t old_item_count = doc->item_count;
    doc->item_count = browser_document__fold_repeated_text(doc, text, len, &heading_level, &link_index);
    /* A landmark that just opened pins its item_index to "wherever the next
     * item lands" (see browser_document__add_landmark()) before it's seen
     * that item's actual content. When that first item turns out to be a
     * fold -- e.g. a nav widget's own label repeating the link that sat
     * right before <nav> opened, exactly the case
     * browser_document__fold_repeated_text() is written to catch -- the fold
     * rewinds item_count back past the pinned index, orphaning it: nothing
     * ever lands there again until unrelated later content happens to grow
     * item_count back up that far, so 'a'/'n' in modules/browser end up
     * jumping to the wrong item (commonly indistinguishable from the top of
     * the page). Retarget a pin that's exactly the old item_count -- i.e.
     * one this fold's rewind just orphaned -- to the folded item, which is
     * genuinely where that landmark's (deduplicated) content now starts. */
    if (doc->item_count < old_item_count) {
        if (doc->main_item_index >= 0 && (size_t)doc->main_item_index == old_item_count)
            doc->main_item_index = (int)doc->item_count;
        if (doc->article_item_index >= 0 && (size_t)doc->article_item_index == old_item_count)
            doc->article_item_index = (int)doc->item_count;
        if (doc->nav_item_index >= 0 && (size_t)doc->nav_item_index == old_item_count)
            doc->nav_item_index = (int)doc->item_count;
        if (doc->footer_item_index >= 0 && (size_t)doc->footer_item_index == old_item_count)
            doc->footer_item_index = (int)doc->item_count;
        browser_document__retarget_anchors(doc, old_item_count);
    }
    if (!browser_ext__reserve(
            (const void **)&doc->text_pool, &doc->text_pool_cap, doc->text_pool_len, len,
            BROWSER_INITIAL_TEXT_CAP, doc->text_pool_max
        )) {
        doc->truncated = true;
        /* Fit whatever still fits rather than dropping the whole run. */
        len = doc->text_pool_len < doc->text_pool_cap ? doc->text_pool_cap - doc->text_pool_len : 0;
        if (len == 0) return;
    }
    if (memory__external_memcpy(doc->text_pool, doc->text_pool_len, text, len) != BRUCE_OK) {
        doc->truncated = true;
        return;
    }
    browser_item_t *item = browser_document__new_item(doc);
    if (item == NULL) return; /* Bytes are written but unreferenced; harmless. */
    item->kind = (uint8_t)BROWSER_ITEM_TEXT;
    item->text_offset = (uint16_t)doc->text_pool_len;
    item->text_len = (uint16_t)len;
    item->heading_level = (int8_t)heading_level;
    item->link_index = (int16_t)link_index;
    item->style = style;
    doc->text_pool_len += len;
}

uint8_t browser_document__intern_style(browser_document_t *doc, const browser_item_style_t *style) {
    if (doc == NULL || style == NULL) return 0;
    for (size_t i = 0; i < doc->style_count; ++i) {
        if (memcmp(&doc->styles[i], style, sizeof(*style)) == 0) return (uint8_t)i;
    }
    if (doc->style_count >= doc->style_cap &&
        !browser_document__grow((void **)&doc->styles, &doc->style_cap, sizeof(*doc->styles), BROWSER_MAX_STYLES)) {
        return 0;
    }
    doc->styles[doc->style_count] = *style;
    return (uint8_t)doc->style_count++;
}

void browser_document__add_block(browser_document_t *doc, bool start, uint8_t style) {
    if (doc == NULL) return;
    if (!start && doc->item_count > 0 && doc->items[doc->item_count - 1].kind == BROWSER_ITEM_BLOCK_START) {
        doc->item_count--; /* Nothing was drawn inside it: drop the empty block. */
        doc->block_count--;
        return;
    }
    browser_item_t *item = browser_document__new_item(doc);
    if (item == NULL) return;
    item->kind = (uint8_t)(start ? BROWSER_ITEM_BLOCK_START : BROWSER_ITEM_BLOCK_END);
    item->style = style;
    if (start) doc->block_count++;
}

void browser_document__add_table_item(browser_document_t *doc, browser_item_kind_t kind, uint8_t style) {
    if (doc == NULL) return;
    browser_item_t *item = NULL;
    if (kind != BROWSER_ITEM_TABLE_START && doc->item_count > 0) {
        /* The break that ended the cell before is no content of it: reuse its slot. */
        browser_item_t *last = &doc->items[doc->item_count - 1];
        if (last->kind == BROWSER_ITEM_LINE_BREAK || last->kind == BROWSER_ITEM_PARAGRAPH_BREAK) item = last;
    }
    if (item == NULL) item = browser_document__new_item(doc);
    if (item == NULL) return;
    *item = (browser_item_t){.kind = (uint8_t)kind, .link_index = -1, .image_index = -1, .style = style};
    item->nav_group = doc->nav_group;
    if ((doc->styles[style].flags & BROWSER_STYLE_BACKGROUND) != 0) doc->block_count++; /* Drawn like a block. */
}

void browser_document__set_page_background(browser_document_t *doc, uint16_t color) {
    if (doc == NULL) return;
    doc->page_background = color;
    doc->has_page_background = true;
}

int browser_document__add_link(browser_document_t *doc, const char *url) {
    if (doc == NULL || url == NULL) return -1;
    browser_link_t link;
    memset(&link, 0, sizeof(link));
    snprintf(link.url, sizeof(link.url), "%s", url);

    return browser_document__add_target(doc, &link);
}

int browser_document__add_target(browser_document_t *doc, const browser_link_t *target) {
    if (!doc || !target) return -1;
    if (!browser_ext__reserve(
            (const void **)&doc->links, &doc->link_cap, doc->link_count * sizeof(*target), sizeof(*target),
            BROWSER_INITIAL_LINK_CAP * sizeof(*target), doc->link_max * sizeof(*target)
        )) {
        doc->truncated = true;
        return -1;
    }
    if (memory__external_memcpy(doc->links, doc->link_count * sizeof(*target), target, sizeof(*target)) != BRUCE_OK) {
        doc->truncated = true;
        return -1;
    }
    return (int)doc->link_count++;
}

static bool browser_document__mentions_logo(const char *text) {
    for (; *text; ++text) {
        if (strncasecmp(text, "logo", 4) == 0) return true;
    }
    return false;
}

void browser_document__add_image(browser_document_t *doc, const char *url, const char *alt, size_t alt_len) {
    if (doc == NULL || url == NULL) return;

    /* Built in a local first, then committed with one external_write() below
     * -- external storage can't be filled in place field-by-field the way
     * &doc->images[i] used to be, since a write there needs a fully-formed
     * value up front (see browser_ext__reserve()'s comment). */
    browser_image_ref_t image;
    memset(&image, 0, sizeof(image));
    snprintf(image.url, sizeof(image.url), "%s", url);
    if (alt != NULL && alt_len > 0) {
        if (alt_len >= sizeof(image.alt)) alt_len = sizeof(image.alt) - 1u;
        memcpy(image.alt, alt, alt_len);
        image.alt[alt_len] = '\0';
    }

    if (!browser_ext__reserve(
            (const void **)&doc->images, &doc->image_cap, doc->image_count * sizeof(image), sizeof(image),
            BROWSER_INITIAL_IMAGE_CAP * sizeof(image), (size_t)BROWSER_MAX_IMAGES * sizeof(image)
        )) {
        doc->truncated = true;
        return;
    }
    if (memory__external_memcpy(doc->images, doc->image_count * sizeof(image), &image, sizeof(image)) !=
        BRUCE_OK) {
        doc->truncated = true;
        return;
    }

    browser_item_t *item = browser_document__new_item(doc);
    if (item == NULL) return; /* Bytes are written but unreferenced; harmless. */
    item->kind = (uint8_t)BROWSER_ITEM_IMAGE;
    item->image_index = (int16_t)doc->image_count++;
    if (doc->nav_group && doc->logo_image < 0 &&
        (browser_document__mentions_logo(image.alt) || browser_document__mentions_logo(image.url))) {
        doc->logo_image = item->image_index;
    }
}

void browser_document__add_anchor(browser_document_t *doc, const char *name, size_t len) {
    if (doc == NULL || name == NULL || len == 0) return;
    browser_anchor_t anchor = {.item_index = (uint16_t)doc->item_count};
    if (len >= sizeof(anchor.name)) len = sizeof(anchor.name) - 1u;
    memcpy(anchor.name, name, len);
    anchor.name[len] = '\0';
    if (!browser_ext__reserve(
            (const void **)&doc->anchors, &doc->anchor_cap, doc->anchor_count * sizeof(anchor), sizeof(anchor),
            BROWSER_INITIAL_ANCHOR_CAP * sizeof(anchor), (size_t)BROWSER_MAX_ANCHORS * sizeof(anchor)
        )) {
        doc->truncated = true;
        return;
    }
    if (memory__external_memcpy(doc->anchors, doc->anchor_count * sizeof(anchor), &anchor, sizeof(anchor)) ==
        BRUCE_OK) {
        doc->anchor_count++;
    }
}

bool browser_document__find_anchor(const browser_document_t *doc, const char *name, size_t *out_item_index) {
    if (doc == NULL || name == NULL || out_item_index == NULL) return false;
    for (size_t i = 0; i < doc->anchor_count; ++i) {
        if (strcmp(doc->anchors[i].name, name) == 0) {
            *out_item_index = doc->anchors[i].item_index;
            return true;
        }
    }
    return false;
}

void browser_document__add_landmark(browser_document_t *doc, browser_landmark_kind_t kind) {
    if (doc == NULL) return;
    int *slot = kind == BROWSER_LANDMARK_MAIN      ? &doc->main_item_index
                : kind == BROWSER_LANDMARK_ARTICLE ? &doc->article_item_index
                : kind == BROWSER_LANDMARK_NAV     ? &doc->nav_item_index
                                                    : &doc->footer_item_index;
    if (*slot < 0) *slot = (int)doc->item_count;
}

void browser_document__add_menu_button(browser_document_t *doc) {
    if (doc->menu_link >= 0) return;
    browser_document__add_break(doc, false);
    int link = browser_document__add_link(doc, "");
    if (link < 0) return;
    browser_item_t *item = browser_document__new_item(doc);
    if (item == NULL) return;
    item->kind = BROWSER_ITEM_NAV_HEADER;
    item->link_index = (int16_t)link;
    doc->menu_link = link;
    doc->nav_item_index = (int)doc->item_count - 1;
}

void browser_document__add_break(browser_document_t *doc, bool paragraph) {
    if (doc == NULL) return;
    if (doc->item_count == 0) return; /* Nothing above to separate from -- would just be leading blank space. */

    /* Several block elements can close back to back (nested <div>s, a
     * heading forcing a break before it right after a paragraph's own
     * closing break, an image's own before/after breaks landing next to
     * markup that already emitted one, ...) -- browsers collapse that whole
     * run down to a single blank line, not one per closing tag, so do the
     * same: fold a new break into the last item instead of stacking another
     * one on, keeping paragraph (the stronger gap) if either call asked for
     * it. */
    browser_item_t *last = &doc->items[doc->item_count - 1];
    /* Its top edge already starts a fresh line. */
    if (last->kind == BROWSER_ITEM_BLOCK_START || last->kind == BROWSER_ITEM_TABLE_START ||
        last->kind == BROWSER_ITEM_TABLE_ROW || last->kind == BROWSER_ITEM_TABLE_CELL) {
        return;
    }
    if (last->kind == BROWSER_ITEM_LINE_BREAK || last->kind == BROWSER_ITEM_PARAGRAPH_BREAK) {
        if (paragraph) last->kind = (uint8_t)BROWSER_ITEM_PARAGRAPH_BREAK;
        return;
    }

    browser_item_t *item = browser_document__new_item(doc);
    if (item == NULL) return;
    item->kind = (uint8_t)(paragraph ? BROWSER_ITEM_PARAGRAPH_BREAK : BROWSER_ITEM_LINE_BREAK);
}
