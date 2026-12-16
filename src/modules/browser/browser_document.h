#pragma once

/*
 * In-memory representation of one fetched page: a flat, ordered list of
 * content items plus the text/link/image data they point into. This is
 * deliberately not a DOM -- see browser_page.h for how it's built directly
 * from core_sdk/html.h's streaming parser events. browser_layout.h walks it
 * to word-wrap and position each item for drawing.
 *
 * All storage here is capped (see the BROWSER_MAX_* constants below): a page
 * that exceeds a cap is simply truncated rather than failing outright, and
 * `truncated` is set so the caller can say so.
 *
 * text_pool, links, and images are only ever appended to during parsing,
 * then read-only afterward -- so they live in a memory__external_malloc()
 * allocation (PSRAM, or swap carved out of flash where there's no PSRAM)
 * instead of the process-owned internal heap, the same way core/http/http.c
 * keeps a response body off the internal heap once it's known to be
 * sizeable. That leaves more internal RAM free for things that must live
 * there, in particular mbedTLS's own per-request TLS buffers during an inline image
 * fetch. items stays on the internal heap: it's walked byte-by-byte on
 * *every* draw (word-wrap layout re-runs on every redraw, not just once per
 * navigation, and does so 2-3 times per frame -- see browser_render.c) and
 * is the one structure where flash-mmap read latency would risk visible
 * scroll jank; images and links are only touched when a link or image token
 * is actually being drawn, a much smaller fraction of a walk.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

#define BROWSER_URL_MAX 400
#define BROWSER_ALT_MAX 96
#define BROWSER_TITLE_MAX 96
#define BROWSER_ANCHOR_MAX 96

/* Caps chosen to keep one document's worst-case footprint in the tens of KB:
 * BROWSER_MAX_TEXT_BYTES text pool + BROWSER_MAX_ITEMS * sizeof(item) +
 * link/image arrays, comfortably affordable from PSRAM/internal heap on every
 * supported board. */
#define BROWSER_MAX_TEXT_BYTES (48u * 1024u)
#define BROWSER_MAX_ITEMS 1024u
#define BROWSER_MAX_LINKS 256u
/* With PSRAM a page may be longer: its items live there instead (see
 * browser_document_t.items_external), so they cost no internal RAM. */
#define BROWSER_MAX_ITEMS_PSRAM 4096u
#define BROWSER_MAX_LINKS_PSRAM 512u
#define BROWSER_MAX_IMAGES 64u
#define BROWSER_MAX_ANCHORS 128u
#define BROWSER_NAV_ROOT 1u
#define BROWSER_NAV_GROUPS 64u /* Extra levels flatten into their nearest stored parent. */
/* Distinct text styles one page may use; past it text gets the default style. */
#define BROWSER_MAX_STYLES 255u

typedef enum {
    BROWSER_ITEM_TEXT,
    BROWSER_ITEM_IMAGE,
    BROWSER_ITEM_NAV_HEADER,
    BROWSER_ITEM_LINE_BREAK,
    BROWSER_ITEM_PARAGRAPH_BREAK,
    /* A block with a CSS background starts (its color is the item's style
     * background) and ends; text in between is drawn on that background. */
    BROWSER_ITEM_BLOCK_START,
    BROWSER_ITEM_BLOCK_END,
    /* A table: rows and cells start where these items are and end at the
     * next row, cell or table end. The items' style holds their background
     * and the cell's alignment. Tables inside a cell are flattened into it. */
    BROWSER_ITEM_TABLE_START,
    BROWSER_ITEM_TABLE_ROW,
    BROWSER_ITEM_TABLE_CELL,
    BROWSER_ITEM_TABLE_END,
} browser_item_kind_t;

/* Packed to 12 bytes (down from 24 as plain `int`/`size_t` fields) -- this is
 * the one array that's never moved off the internal heap (see the comment
 * above), and BROWSER_MAX_ITEMS=1024 of them is otherwise the single largest
 * internal-RAM consumer the browser module has. Every field's range is
 * already bounded by one of the BROWSER_MAX_* caps below, so the narrower
 * types lose no information -- see the _Static_assert()s further down that
 * fail the build if a cap is ever widened past what a field can hold. */
typedef struct {
    uint8_t kind;          /* browser_item_kind_t. */
    int8_t heading_level;  /* 0 = normal text, 1-6 = <h1>-<h6>. */
    int16_t link_index;    /* -1 when not part of a link, else index into links[]. */
    int16_t image_index;   /* BROWSER_ITEM_IMAGE only; index into images[]. */
    uint16_t text_offset;  /* BROWSER_ITEM_TEXT: byte offset into text_pool. */
    uint16_t text_len;
    uint8_t style;         /* Index into styles[]; 0 is the default look. */
    uint8_t nav_group; /* Zero for page content, otherwise the owning menu. */
} browser_item_t;

_Static_assert(BROWSER_MAX_TEXT_BYTES - 1 <= 0xFFFFu, "text_offset/text_len no longer fit uint16_t");
_Static_assert(BROWSER_MAX_LINKS_PSRAM <= 0x7FFFu, "link_index no longer fits int16_t");
_Static_assert(BROWSER_MAX_IMAGES <= 0x7FFFu, "image_index no longer fits int16_t");
_Static_assert(BROWSER_MAX_STYLES <= 0xFFu, "style no longer fits uint8_t");

#define BROWSER_STYLE_COLOR (1u << 0)      /* `color` replaces the theme's text, link or heading color. */
#define BROWSER_STYLE_BACKGROUND (1u << 1) /* `background` is drawn behind the text, or fills a block. */
#define BROWSER_STYLE_BOLD (1u << 2)
#define BROWSER_STYLE_CENTER (1u << 3)
#define BROWSER_STYLE_RIGHT (1u << 4)
#define BROWSER_STYLE_HEADER (1u << 5) /* On a table cell: a <th>. */

/* How one run of text, or a block, looks: the page's CSS reduced to what the
 * screen can show. Most pages use only a handful of these. */
typedef struct {
    uint16_t color;      /* RGB565, with BROWSER_STYLE_COLOR. */
    uint16_t background; /* RGB565, with BROWSER_STYLE_BACKGROUND. */
    uint8_t flags;       /* BROWSER_STYLE_* */
    uint8_t scale_half;  /* Text size the page asked for, as display__set_text_size() x2; 0 for the default. */
} browser_item_style_t;

typedef struct {
    bool is_info; /* Local detail popup instead of a network destination. */
    union {
        char url[BROWSER_URL_MAX];
        struct {
            char title[48];
            char slug[96];
            char message[BROWSER_URL_MAX - 144];
        } info;
    };
} browser_link_t;

typedef struct {
    char url[BROWSER_URL_MAX];
    char alt[BROWSER_ALT_MAX];
} browser_image_ref_t;

typedef struct {
    char name[BROWSER_ANCHOR_MAX];
    uint16_t item_index;
} browser_anchor_t;

/* Named regions modules/browser's own keybindings jump straight to (see
 * browser_app.c's 'a'/'n' handling) -- mirrors bruce_html_landmark_t
 * (core_sdk/html.h) one-to-one; kept as its own type so this header doesn't
 * have to depend on the HTML parser's. */
typedef enum {
    BROWSER_LANDMARK_MAIN,
    BROWSER_LANDMARK_ARTICLE,
    BROWSER_LANDMARK_NAV,
    BROWSER_LANDMARK_FOOTER,
} browser_landmark_kind_t;

typedef struct {
    const char *text_pool; /* Externally backed -- see the comment above. */
    size_t text_pool_len;
    size_t text_pool_cap;

    browser_item_t *items;
    size_t item_count;
    size_t item_cap;
    size_t item_max;     /* BROWSER_MAX_ITEMS, or BROWSER_MAX_ITEMS_PSRAM. */
    bool items_external; /* items is in PSRAM (memory__external_malloc_writable()). */
    size_t link_max;     /* BROWSER_MAX_LINKS, or BROWSER_MAX_LINKS_PSRAM. */

    /* Read on every draw like items, so also on the internal heap. styles[0]
     * is the default look. */
    browser_item_style_t *styles;
    size_t style_count;
    size_t style_cap;
    size_t block_count; /* BROWSER_ITEM_BLOCK_START items. */
    bool has_page_background;
    uint16_t page_background; /* RGB565: the <html>/<body> background, with has_page_background. */

    const browser_link_t *links; /* Externally backed -- see the comment above. */
    size_t link_count;
    size_t link_cap;

    const browser_image_ref_t *images; /* Externally backed -- see the comment above. */
    size_t image_count;
    size_t image_cap;

    const browser_anchor_t *anchors; /* Externally backed -- see the comment above. */
    size_t anchor_count;
    size_t anchor_cap;

    /* item_index of the first <main>/<article>/<nav>/<footer> seen while
     * parsing, or -1 if the page has none -- see
     * browser_document__add_landmark(). */
    int main_item_index;
    int article_item_index;
    int nav_item_index;
    int menu_link; /* Synthetic link for the page's Menu button, or -1. */
    uint8_t nav_group; /* Current menu while parsing, zero outside navigation. */
    uint8_t nav_last;
    uint8_t nav_parent[BROWSER_NAV_GROUPS];
    uint16_t nav_start[BROWSER_NAV_GROUPS]; /* First item inside each submenu. */
    int logo_image; /* First navigation logo, or -1. */
    int footer_item_index;

    char title[BROWSER_TITLE_MAX];
    char url[BROWSER_URL_MAX]; /* This page's own resolved URL. */
    bool truncated;            /* A cap above was hit; the page is incomplete. */
} browser_document_t;

bruce_result_t browser_document__create(browser_document_t **out_doc);
void browser_document__destroy(browser_document_t *doc);

/* Clears content for reuse across navigations without releasing the backing
 * arrays, so repeated navigation doesn't repeatedly reallocate from scratch. */
void browser_document__reset(browser_document_t *doc);

void browser_document__set_url(browser_document_t *doc, const char *url);
void browser_document__set_title(browser_document_t *doc, const char *title, size_t len);

/* Appends a text run. No-op once BROWSER_MAX_TEXT_BYTES or BROWSER_MAX_ITEMS
 * is reached (sets `truncated`). An exact repeat of the item immediately
 * before this one (one intervening break allowed) is folded into it instead
 * of appended separately -- see browser_document__fold_repeated_text() in the
 * .c file. */
void browser_document__add_text(
    browser_document_t *doc, const char *text, size_t len, int heading_level, int link_index, uint8_t style
);

/* Returns the index of `style` in doc->styles, adding it if new; 0 (the
 * default) once BROWSER_MAX_STYLES are in use. */
uint8_t browser_document__intern_style(browser_document_t *doc, const browser_item_style_t *style);

/* Starts or ends a block drawn on `style`'s background. */
void browser_document__add_block(browser_document_t *doc, bool start, uint8_t style);

void browser_document__set_page_background(browser_document_t *doc, uint16_t color);

/* Adds a BROWSER_ITEM_TABLE_* item. */
void browser_document__add_table_item(browser_document_t *doc, browser_item_kind_t kind, uint8_t style);

/* Grows an external-memory array (see memory__external_malloc()) to hold at
 * least `used + extra` bytes, keeping the `used` bytes already in it. Starts
 * at `initial` bytes and never exceeds `hard_max`. Shared by the browser's
 * other external arrays. */
bool browser_ext__reserve(
    const void **data, size_t *capacity, size_t used, size_t extra, size_t initial, size_t hard_max
);

/* Registers a link target and returns its index for use as add_text()'s
 * `link_index`, or -1 once BROWSER_MAX_LINKS is reached (the surrounding text
 * still renders, just without a clickable target). */
int browser_document__add_link(browser_document_t *doc, const char *url);
int browser_document__add_target(browser_document_t *doc, const browser_link_t *target);

/* Registers an image reference as its own item. Silently dropped once
 * BROWSER_MAX_IMAGES or BROWSER_MAX_ITEMS is reached. */
void browser_document__add_image(browser_document_t *doc, const char *url, const char *alt, size_t alt_len);

void browser_document__add_anchor(browser_document_t *doc, const char *name, size_t len);
bool browser_document__find_anchor(const browser_document_t *doc, const char *name, size_t *out_item_index);

/* Records the item index of the *first* <main>/<article>/<nav>/<footer> of a
 * given kind seen while parsing; later ones of the same kind are ignored.
 * Read back directly via
 * doc->main_item_index/article_item_index/nav_item_index/footer_item_index
 * (-1 if that kind never appeared). */
void browser_document__add_landmark(browser_document_t *doc, browser_landmark_kind_t kind);

/* One popup button for all navigation regions, including nested sidebars. */
void browser_document__add_menu_button(browser_document_t *doc);

void browser_document__add_break(browser_document_t *doc, bool paragraph);

/* Trims the items array's capacity down to its actual item_count, releasing
 * whatever doubling-growth slack is left over (up to ~2x item_count worth,
 * right after the last add_*() call that grew it). Call once after a page is
 * fully parsed -- there's no reason to keep spare growth headroom around for
 * a document that won't be added to again until the next navigation resets
 * it. A no-op if there's nothing to reclaim. */
void browser_document__shrink_to_fit(browser_document_t *doc);
