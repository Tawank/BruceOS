#include "browser_page.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "browser_css.h"
#include "browser_style.h"
#include "browser_store.h"
#include "core_sdk/config.h"
#include "core_sdk/display.h"
#include "core_sdk/html.h"
#include "core_sdk/http.h"
#include "core_sdk/memory.h"

#define BROWSER_PAGE_MAX_RESPONSE_BYTES (512u * 1024u)
#define BROWSER_PAGE_USER_AGENT "Bruce-Browser/1.0"
/* Per load_step(): enough to keep up with the network, short enough that
 * input is checked again quickly on a slow device. */
#define BROWSER_PAGE_READ_CHUNK 1024u
#define BROWSER_PAGE_READS_PER_STEP 8
/* External stylesheets per page: how many, how much of each is read, and how
 * much of all of them. Without PSRAM they cost swap and time, and the HTML
 * read meanwhile is kept in swap too (see browser_page__hold()), so there the
 * limits are much lower and a page waits for them only for so long. */
#define BROWSER_PAGE_MAX_SHEETS 24
#define BROWSER_PAGE_PSRAM_SHEETS 24
#define BROWSER_PAGE_PSRAM_SHEET_BYTES (192u * 1024u)
#define BROWSER_PAGE_PSRAM_CSS_BYTES (1536u * 1024u)
#define BROWSER_PAGE_PSRAM_HOLD_BYTES BROWSER_PAGE_MAX_RESPONSE_BYTES
#define BROWSER_PAGE_SMALL_SHEETS 4
#define BROWSER_PAGE_SMALL_SHEET_BYTES (64u * 1024u)
#define BROWSER_PAGE_SMALL_CSS_BYTES (128u * 1024u)
/* Two swap pages let a single HTTP worker finish a medium-sized HTML
 * response before it starts the queued theme stylesheets. */
#define BROWSER_PAGE_SMALL_HOLD_BYTES (128u * 1024u)
/* A stylesheet whose first this many bytes give nothing Bruce can use is
 * left unread: color themes and the like, which would spend the budget. */
#define BROWSER_PAGE_SHEET_IDLE_BYTES (32u * 1024u)
/* Author colors closer than this contrast ratio to what they sit on are
 * replaced, so text stays readable on Bruce's dark theme. */
#define BROWSER_PAGE_MIN_CONTRAST 2.0f
#define BROWSER_PAGE_MIN_THEME_CONTRAST 3.0f

/* Longest indent marker browser_page__add_list_marker() will build, sized for
 * BROWSER_PAGE_MAX_INDENT levels of "  " plus "- " -- comfortably under this
 * even at that cap, but small screens can't afford deep indents anyway (see
 * BROWSER_PAGE_MAX_INDENT). */
#define BROWSER_PAGE_LIST_MARKER_MAX 16
/* Nesting levels beyond this render at the same indent as this one -- a
 * small screen has no room to keep stepping in further, and a reader can
 * still tell items apart by which heading they follow. */
#define BROWSER_PAGE_MAX_INDENT 3

typedef struct {
    browser_document_t *doc;
    browser_store_t *store;
    bruce_html_parser_t *parser;
    /* Both NULL when CSS couldn't be set up: the page then shows unstyled. */
    browser_css_t *css;
    browser_style_t *style;
    int current_link;
    int current_heading;
    bool skip_style; /* Inside a <style> whose media doesn't apply. */
    /* Open <table>s: only the outermost one is laid out as a table, the
     * ones inside its cells flow as text. */
    int table_depth;
    bool table_row_open; /* The outermost table has a row to put cells in. */
    /* Theme colors as 0xRRGGBB, for the readability checks. */
    uint32_t theme_background, theme_text, theme_link, theme_heading;
    /* Stylesheet URLs, one after another with their '\0', in external memory. */
    const char *sheet_urls;
    size_t sheet_urls_len, sheet_urls_cap;
    uint16_t sheet_offsets[BROWSER_PAGE_MAX_SHEETS];
    size_t sheet_count;
    size_t sheet_max;  /* Stylesheets this board fetches. */
    bool sheets_off;   /* No more are fetched: the budget is spent or the page couldn't wait. */
} browser_page_event_state_t;

struct browser_page_load {
    browser_page_event_state_t state;
    bruce_http_job_id_t job;
    size_t received;
    int status_code;
    bool html_done;              /* The HTML response is over... */
    bruce_result_t html_result;  /* ...with this result. */
    bool done;                   /* Everything is parsed. */
    bruce_result_t result;       /* Once done. */

    /* HTML read but not parsed yet: the parser paused at a stylesheet. External memory. */
    const char *hold;
    size_t hold_len, hold_pos, hold_cap;

    size_t sheet_next; /* Next of state.sheet_offsets to fetch. */
    char sheet_url[BROWSER_URL_MAX];
    size_t sheet_bytes;  /* Most read of one stylesheet. */
    size_t sheet_read;   /* Of the one loading, while it has given nothing. */
    size_t sheet_rules;  /* browser_css__kept() when it started. */
    size_t css_left;     /* Stylesheet bytes still to be read on this page. */
    size_t hold_max;     /* HTML kept while a stylesheet loads, before giving up on it. */
    bruce_http_job_id_t css_job;
    bool css_active;
};

/* ---- Colors ------------------------------------------------------------------------ */

static uint32_t browser_page__rgb888(bruce_display_color_t color) {
    uint32_t r = (color >> 11) & 0x1Fu, g = (color >> 5) & 0x3Fu, b = color & 0x1Fu;
    return (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}

static bruce_display_color_t browser_page__rgb565(uint32_t rgb) {
    return display__color565((uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb);
}

static float browser_page__luminance(uint32_t rgb) {
    float r = (float)((rgb >> 16) & 0xFFu) / 255.0f;
    float g = (float)((rgb >> 8) & 0xFFu) / 255.0f;
    float b = (float)(rgb & 0xFFu) / 255.0f;
    return 0.2126f * powf(r, 2.2f) + 0.7152f * powf(g, 2.2f) + 0.0722f * powf(b, 2.2f);
}

static float browser_page__contrast(uint32_t a, uint32_t b) {
    float la = browser_page__luminance(a), lb = browser_page__luminance(b);
    return la > lb ? (la + 0.05f) / (lb + 0.05f) : (lb + 0.05f) / (la + 0.05f);
}

/* The look of text at the current position: the page's CSS, made readable. */
static uint8_t browser_page__text_style(browser_page_event_state_t *state) {
    if (state->style == NULL) return 0;
    const browser_style_computed_t *c = browser_style__current(state->style);
    browser_item_style_t style = {0};
    uint32_t under = c->text_background != 0 ? c->text_background : c->backdrop;
    uint32_t under_rgb = under != 0 ? under & 0xFFFFFFu : state->theme_background;
    uint32_t color = c->color != 0 ? c->color & 0xFFFFFFu : 0;
    if (c->color != 0 && browser_page__contrast(color, under_rgb) < BROWSER_PAGE_MIN_CONTRAST) color = 0;
    if (c->color == 0 || color == 0) {
        /* The theme's color, unless the page's background makes it unreadable. */
        uint32_t theme = state->current_heading > 0 ? state->theme_heading
                         : state->current_link >= 0 ? state->theme_link
                                                    : state->theme_text;
        if (under != 0 && browser_page__contrast(theme, under_rgb) < BROWSER_PAGE_MIN_THEME_CONTRAST) {
            color = browser_page__luminance(under_rgb) > 0.18f ? 0x000000u : 0xFFFFFFu;
            style.flags |= BROWSER_STYLE_COLOR;
        }
    } else {
        style.flags |= BROWSER_STYLE_COLOR;
    }
    if ((style.flags & BROWSER_STYLE_COLOR) != 0) style.color = browser_page__rgb565(color);
    if (c->text_background != 0) {
        style.flags |= BROWSER_STYLE_BACKGROUND;
        style.background = browser_page__rgb565(c->text_background & 0xFFFFFFu);
    }
    if (c->bold) style.flags |= BROWSER_STYLE_BOLD;
    if (c->align == BROWSER_CSS_ALIGN_CENTER) style.flags |= BROWSER_STYLE_CENTER;
    else if (c->align == BROWSER_CSS_ALIGN_RIGHT) style.flags |= BROWSER_STYLE_RIGHT;
    if (c->font_author) {
        /* 16 px is the normal size 2; the screen has room for 1 to 4. */
        long half = lroundf(c->font_px / 4.0f);
        style.scale_half = (uint8_t)(half < 2 ? 2 : half > 8 ? 8 : half);
    }
    return browser_document__intern_style(state->doc, &style);
}

/* ---- Elements ---------------------------------------------------------------------- */

/* Undoes what browser_page__open_element() added for an element that closes.
 * `implicit`: closed by another tag, so core_sdk/html.h didn't end its paragraph. */
static void browser_page__close_entry(
    browser_page_event_state_t *state, const browser_style_entry_t *entry, bool implicit
) {
    if (entry->computed.hidden) return;
    if (entry->table && --state->table_depth == 0) {
        browser_document__add_table_item(state->doc, BROWSER_ITEM_TABLE_END, 0);
        return;
    }
    if (entry->block_open) browser_document__add_block(state->doc, false, 0);
    if (entry->break_added) browser_document__add_break(state->doc, false);
    else if (implicit && entry->computed.display == BROWSER_CSS_DISPLAY_BLOCK) {
        /* As core_sdk/html.h would have: a gap after a paragraph, a plain line break after the rest (<li>, <td>, ...). */
        browser_document__add_break(state->doc, entry->tag == browser_css__hash("p", 1));
    }
}

/* Closes `count` elements; the last one is the element the end tag names, if `named`. */
static void browser_page__close_elements(browser_page_event_state_t *state, size_t count, bool named) {
    for (size_t i = 0; i < count; ++i) {
        browser_style_entry_t entry = browser_style__pop(state->style);
        browser_page__close_entry(state, &entry, !(named && i + 1 == count));
        state->doc->nav_group = entry.nav_group;
    }
}

static bool browser_page__is_tag(const bruce_html_event_t *event, const char *tag) {
    size_t len = strlen(tag);
    return event->text_len == len && memcmp(event->text, tag, len) == 0;
}

/* The look of a table, row or cell item: its background. */
static uint8_t browser_page__background_style(browser_page_event_state_t *state, const browser_style_computed_t *c) {
    browser_item_style_t style = {0};
    if (c->background != 0) {
        style.flags = BROWSER_STYLE_BACKGROUND;
        style.background = browser_page__rgb565(c->background & 0xFFFFFFu);
    }
    return browser_document__intern_style(state->doc, &style);
}

/* Adds the item of a table element; false when it isn't part of the outermost table's structure. */
static bool browser_page__open_table_part(browser_page_event_state_t *state, browser_style_entry_t *entry) {
    uint32_t tag = entry->tag;
    if (tag == browser_css__hash("table", 5)) {
        entry->table = true;
        if (state->table_depth++ > 0) return false;
        browser_document__add_break(state->doc, false);
        browser_document__add_table_item(
            state->doc, BROWSER_ITEM_TABLE_START, browser_page__background_style(state, &entry->computed)
        );
        state->table_row_open = false;
        return true;
    }
    if (state->table_depth != 1) return false;
    bool cell = tag == browser_css__hash("td", 2) || tag == browser_css__hash("th", 2);
    if (tag == browser_css__hash("tr", 2) || (cell && !state->table_row_open)) {
        browser_document__add_table_item(
            state->doc, BROWSER_ITEM_TABLE_ROW, cell ? 0 : browser_page__background_style(state, &entry->computed)
        );
        state->table_row_open = true;
    }
    if (cell) {
        browser_item_style_t style = state->doc->styles[browser_page__background_style(state, &entry->computed)];
        if (tag == browser_css__hash("th", 2)) style.flags |= BROWSER_STYLE_HEADER;
        browser_document__add_table_item(
            state->doc, BROWSER_ITEM_TABLE_CELL, browser_document__intern_style(state->doc, &style)
        );
    }
    return cell || tag == browser_css__hash("tr", 2) || tag == browser_css__hash("thead", 5) ||
           tag == browser_css__hash("tbody", 5) || tag == browser_css__hash("tfoot", 5);
}

static void browser_page__open_element(browser_page_event_state_t *state, const bruce_html_event_t *event) {
    if (browser_page__is_tag(event, "style")) {
        /* A <style media="print"> and the like is not for this screen. */
        state->skip_style = !browser_css__media_matches(state->css, event->media, event->media_len);
        browser_css__begin_sheet(state->css);
    }
    browser_page__close_elements(
        state, browser_style__implicit_closes(state->style, event->text, event->text_len), false
    );
    browser_style_entry_t *entry = browser_style__push(state->style, event);
    browser_document_t *doc = state->doc;
    entry->nav_group = doc->nav_group;
    const browser_style_computed_t *c = &entry->computed;
    if (c->hidden) return;
    if (c->in_nav && !doc->nav_group && state->table_depth == 0) {
        browser_document__add_menu_button(doc);
        doc->nav_group = BROWSER_NAV_ROOT;
    } else if (doc->nav_group && doc->nav_last + 1u < BROWSER_NAV_GROUPS &&
               (browser_page__is_tag(event, "nav") ||
                ((browser_page__is_tag(event, "ul") || browser_page__is_tag(event, "ol")) &&
                 browser_style__top_is(state->style, 1, "li")))) {
        uint8_t group = ++doc->nav_last;
        doc->nav_parent[group] = doc->nav_group;
        doc->nav_start[group] = (uint16_t)doc->item_count;
        doc->nav_group = group;
    }
    if (browser_style__is_page_element(entry->tag)) {
        if (c->background != 0) {
            browser_document__set_page_background(state->doc, browser_page__rgb565(c->background & 0xFFFFFFu));
        }
        return;
    }
    if (browser_page__open_table_part(state, entry)) return;
    /* A block starts on a new line; core_sdk/html.h only breaks where one ends. */
    if (c->display == BROWSER_CSS_DISPLAY_BLOCK) browser_document__add_break(state->doc, false);
    if (c->background != 0 && c->display == BROWSER_CSS_DISPLAY_BLOCK) {
        browser_item_style_t block = {
            .flags = BROWSER_STYLE_BACKGROUND, .background = browser_page__rgb565(c->background & 0xFFFFFFu)
        };
        browser_document__add_block(state->doc, true, browser_document__intern_style(state->doc, &block));
        entry->block_open = true;
    }
    entry->break_added = entry->needs_break;
}

static void browser_page__close_element(browser_page_event_state_t *state, const bruce_html_event_t *event) {
    if (browser_page__is_tag(event, "style")) browser_css__end_sheet(state->css);
    browser_page__close_elements(state, browser_style__closes(state->style, event->text, event->text_len), true);
}

static void browser_page__add_stylesheet(browser_page_event_state_t *state, const bruce_html_event_t *event) {
    if (state->sheets_off || state->sheet_count >= state->sheet_max || event->text_len >= BROWSER_URL_MAX) return;
    if (!browser_css__media_matches(state->css, event->media, event->media_len)) return;
    if (!browser_ext__reserve(
            (const void **)&state->sheet_urls, &state->sheet_urls_cap, state->sheet_urls_len, event->text_len + 1u, 1024u,
            BROWSER_PAGE_MAX_SHEETS * BROWSER_URL_MAX
        )) {
        return;
    }
    char end = '\0';
    (void)memory__external_memcpy(state->sheet_urls, state->sheet_urls_len, event->text, event->text_len);
    (void)memory__external_memcpy(state->sheet_urls, state->sheet_urls_len + event->text_len, &end, 1);
    state->sheet_offsets[state->sheet_count++] = (uint16_t)state->sheet_urls_len;
    state->sheet_urls_len += event->text_len + 1u;
    /* Fetch it before parsing on, so what follows is drawn with it. */
    html__parser_pause(state->parser);
}

/* <li> nesting depth (BRUCE_HTML_EVENT_LIST_ITEM_START's `value`) is 1 for a
 * top-level item, so it isn't indented; a nested list's items get a leading
 * " - " marker, one level deeper widening it by two spaces each, capped at
 * BROWSER_PAGE_MAX_INDENT so a deeply-nested page (e.g. a wiring-diagram tree
 * several boards deep) doesn't run the marker off a small screen. Emitted as
 * an ordinary text item -- see browser_document__add_text() -- so it just
 * flows into the line ahead of the <li>'s real content with no other layout
 * changes needed. */
static void browser_page__add_list_marker(browser_document_t *doc, int depth) {
    int indent = depth > 1 ? depth - 1 : 0;
    if (indent <= 0) return;
    if (indent > BROWSER_PAGE_MAX_INDENT) indent = BROWSER_PAGE_MAX_INDENT;

    char marker[BROWSER_PAGE_LIST_MARKER_MAX];
    size_t n = 0;
    for (int i = 0; i < 2 * indent - 1 && n < sizeof(marker) - 3u; ++i) marker[n++] = ' ';
    marker[n++] = '-';
    marker[n++] = ' ';
    browser_document__add_text(doc, marker, n, 0, -1, 0);
}

static void browser_page__on_event(const bruce_html_event_t *event, void *context) {
    browser_page_event_state_t *state = context;
    switch (event->type) {
    case BRUCE_HTML_EVENT_TITLE: browser_document__set_title(state->doc, event->text, event->text_len); return;
    case BRUCE_HTML_EVENT_ELEMENT_START: browser_page__open_element(state, event); return;
    case BRUCE_HTML_EVENT_ELEMENT_END: browser_page__close_element(state, event); return;
    case BRUCE_HTML_EVENT_STYLE_TEXT:
        if (!state->skip_style) browser_css__feed(state->css, event->text, event->text_len);
        return;
    case BRUCE_HTML_EVENT_STYLESHEET: browser_page__add_stylesheet(state, event); return;
    case BRUCE_HTML_EVENT_LINK_END: state->current_link = -1; return;
    case BRUCE_HTML_EVENT_HEADING_END: state->current_heading = 0; return;
    default: break;
    }
    /* Everything else is content: none of it shows inside a display:none element. */
    if (state->style != NULL && browser_style__current(state->style)->hidden) return;
    switch (event->type) {
    case BRUCE_HTML_EVENT_TEXT:
        browser_document__add_text(
            state->doc, event->text, event->text_len, state->current_heading, state->current_link,
            browser_page__text_style(state)
        );
        break;
    case BRUCE_HTML_EVENT_LINK_START:
        state->current_link = browser_document__add_link(state->doc, event->text);
        break;
    case BRUCE_HTML_EVENT_IMAGE:
        /* Images are always block-level in this renderer: force them onto
         * their own line regardless of what the markup did. */
        browser_document__add_break(state->doc, true);
        browser_document__add_image(state->doc, event->text, event->alt, event->alt_len);
        browser_document__add_break(state->doc, true);
        break;
    case BRUCE_HTML_EVENT_ANCHOR:
        browser_document__add_anchor(state->doc, event->text, event->text_len);
        break;
    case BRUCE_HTML_EVENT_HEADING_START:
        /* Likewise, always start a heading on a fresh line even if the
         * source markup ran it straight on from preceding loose text. */
        browser_document__add_break(state->doc, true);
        state->current_heading = event->value;
        break;
    case BRUCE_HTML_EVENT_LINE_BREAK:
        browser_document__add_break(state->doc, false);
        break;
    case BRUCE_HTML_EVENT_PARAGRAPH_BREAK:
        browser_document__add_break(state->doc, true);
        break;
    case BRUCE_HTML_EVENT_LANDMARK_START: {
        /* Same reasoning as heading/image above: a <main>/<article>/<nav>/
         * <footer> commonly opens with no line break of its own in the
         * markup (e.g. a secondary <nav> for a table of contents sitting
         * right after a nav item's own link) -- force one so it doesn't run
         * on from whatever came before it. */
        browser_document__add_break(state->doc, true);
        browser_landmark_kind_t kind;
        switch ((bruce_html_landmark_t)event->value) {
        case BRUCE_HTML_LANDMARK_MAIN: kind = BROWSER_LANDMARK_MAIN; break;
        case BRUCE_HTML_LANDMARK_ARTICLE: kind = BROWSER_LANDMARK_ARTICLE; break;
        case BRUCE_HTML_LANDMARK_NAV: kind = BROWSER_LANDMARK_NAV; break;
        default: kind = BROWSER_LANDMARK_FOOTER; break;
        }
        browser_document__add_landmark(state->doc, kind);
        break;
    }
    case BRUCE_HTML_EVENT_LIST_ITEM_START:
        /* Each <li> starts its own line -- a plain one, not a paragraph
         * break, matching how BRUCE_HTML_EVENT_LINE_BREAK now closes it too
         * (see html.h) so list items stay snug against each other -- then
         * gets an indent marker if it's nested. This is the only source of
         * that leading break for the *first* <li> in a list (nothing else
         * forces one between, say, a "Table of contents" label and the list
         * under it); for every later sibling it just folds into the one its
         * predecessor's own close already emitted. */
        browser_document__add_break(state->doc, false);
        if (!state->doc->nav_group) browser_page__add_list_marker(state->doc, event->value);
        break;
    default: break;
    }
}

bool browser_page__normalize_url(const char *raw_url, char *out_url, size_t out_capacity) {
    if (raw_url == NULL || raw_url[0] == '\0' || out_url == NULL) return false;
    int written = strstr(raw_url, "://") != NULL ? snprintf(out_url, out_capacity, "%s", raw_url)
                                                   : snprintf(out_url, out_capacity, "http://%s", raw_url);
    return written >= 0 && (size_t)written < out_capacity;
}

static void browser_page__finish(browser_page_load_t *load) {
    if (load->done) return;
    load->done = true;
    if (load->state.store) browser_store__finish(load->state.store, load->status_code);
    else (void)html__parser_finish(load->state.parser);
    /* Close what the page left open, so every block has its end. */
    if (load->state.style != NULL) {
        browser_page__close_elements(&load->state, browser_style__open_count(load->state.style), false);
    }
    /* The document won't grow again until the next navigation resets it --
     * release whatever doubling-growth slack the items array still holds. */
    browser_document__shrink_to_fit(load->state.doc);
}

static void browser_page__set_theme(browser_page_event_state_t *state) {
    state->theme_background = browser_page__rgb888(config__get_color_background());
    state->theme_text = browser_page__rgb888(config__get_color_text());
    state->theme_link = browser_page__rgb888(config__get_color_primary());
    state->theme_heading = browser_page__rgb888(config__get_color_secondary());
}

static void browser_page__free_state(browser_page_event_state_t *state) {
    if (state->store) browser_store__destroy(state->store);
    if (state->parser != NULL) html__parser_destroy(state->parser);
    browser_style__destroy(state->style);
    browser_css__destroy(state->css);
    if (state->sheet_urls != NULL) (void)memory__external_free(state->sheet_urls);
}

bruce_result_t
browser_page__load_start(const char *url, browser_document_t *doc, browser_page_load_t **out_load) {
    if (url == NULL || url[0] == '\0' || doc == NULL || out_load == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    *out_load = NULL;
    browser_document__reset(doc);
    browser_document__set_url(doc, url);

    browser_page_load_t *load = memory__calloc(1, sizeof(*load));
    if (load == NULL) return BRUCE_ERR_NO_MEMORY;
    load->state.doc = doc;
    load->state.current_link = -1;
    bruce_result_t result;
    if (browser_store__matches(url)) {
        load->state.store = browser_store__create(doc);
        if (!load->state.store) {
            memory__free(load);
            return BRUCE_ERR_NO_MEMORY;
        }
        url = BROWSER_STORE_FEED;
    } else {
        result = html__parser_create(url, browser_page__on_event, &load->state, &load->state.parser);
        if (result != BRUCE_OK) {
            memory__free(load);
            return result;
        }
        bruce_memory_stats_t stats = {0};
        bool psram = memory__get_stats(&stats) == BRUCE_OK && stats.psram_total > 0;
        load->state.sheet_max = psram ? BROWSER_PAGE_PSRAM_SHEETS : BROWSER_PAGE_SMALL_SHEETS;
        load->sheet_bytes = psram ? BROWSER_PAGE_PSRAM_SHEET_BYTES : BROWSER_PAGE_SMALL_SHEET_BYTES;
        load->css_left = psram ? BROWSER_PAGE_PSRAM_CSS_BYTES : BROWSER_PAGE_SMALL_CSS_BYTES;
        load->hold_max = psram ? BROWSER_PAGE_PSRAM_HOLD_BYTES : BROWSER_PAGE_SMALL_HOLD_BYTES;
        /* Without external storage, leave the internal heap for text and
         * networking. Semantic HTML formatting still works without CSS. */
        if ((psram || stats.swap_total > 0) && browser_css__create(display__width(), display__height(), &load->state.css) == BRUCE_OK &&
            browser_style__create(load->state.css, &load->state.style) == BRUCE_OK) {
            html__parser_report_elements(load->state.parser, true);
            browser_page__set_theme(&load->state);
        } else {
            browser_css__destroy(load->state.css);
            load->state.css = NULL;
        }
    }

    const char *headers[] = {"User-Agent", BROWSER_PAGE_USER_AGENT};
    bruce_http_request_t request = {
        .url = url,
        .method = "GET",
        .headers = headers,
        .header_count = 1,
        .max_response_bytes = BROWSER_PAGE_MAX_RESPONSE_BYTES,
        .stream = true,
    };
    result = http__request_start(&request, &load->job);
    if (result != BRUCE_OK) {
        browser_page__free_state(&load->state);
        memory__free(load);
        return result;
    }
    *out_load = load;
    return BRUCE_OK;
}

/* Keeps HTML that can't be parsed yet. Past the limit the page is cut short. */
static void browser_page__hold(browser_page_load_t *load, const char *data, size_t len) {
    if (!browser_ext__reserve(
            (const void **)&load->hold, &load->hold_cap, load->hold_len, len, 4096u, BROWSER_PAGE_MAX_RESPONSE_BYTES
        ) ||
        memory__external_memcpy(load->hold, load->hold_len, data, len) != BRUCE_OK) {
        load->state.doc->truncated = true;
        return;
    }
    load->hold_len += len;
}

/* Parses as much of `data` as the parser takes, holding the rest. */
static void browser_page__parse(browser_page_load_t *load, const char *data, size_t len) {
    size_t used = 0;
    (void)html__parser_feed_partial(load->state.parser, data, len, &used);
    if (used < len) browser_page__hold(load, data + used, len - used);
}

/* Reads one piece of the HTML response. While a stylesheet loads it is only
 * held: that keeps the HTML request moving, so on a board with a single HTTP
 * worker the stylesheet request behind it still gets its turn. */
static bool browser_page__read_html(browser_page_load_t *load, char *chunk, bool hold_only) {
    if (hold_only && load->hold_len + BROWSER_PAGE_READ_CHUNK > load->hold_max) return false;
    size_t len = 0;
    bruce_result_t result =
        http__request_read(load->job, chunk, BROWSER_PAGE_READ_CHUNK, &len, &load->status_code);
    if (result == BRUCE_OK && len > 0) {
        load->received += len;
        if (load->state.store) {
            if (load->status_code >= 200 && load->status_code < 300)
                browser_store__feed(load->state.store, chunk, len);
        } else if (hold_only) browser_page__hold(load, chunk, len);
        else browser_page__parse(load, chunk, len);
        return true;
    }
    if (result == BRUCE_ERR_BUSY) return false;
    load->html_done = true;
    load->html_result = result;
    return true;
}

static void browser_page__end_sheet(browser_page_load_t *load) {
    if (load->css_active) http__request_cancel(load->css_job);
    load->css_active = false;
    browser_css__end_sheet(load->state.css);
}

/* Fetches no more stylesheets on this page; what follows shows without them. */
static void browser_page__stop_sheets(browser_page_load_t *load) {
    browser_page__end_sheet(load);
    load->sheet_next = load->state.sheet_count;
    load->state.sheets_off = true;
}

static void browser_page__start_sheet(browser_page_load_t *load) {
    if (load->css_left == 0) {
        browser_page__stop_sheets(load);
        return;
    }
    /* A copy: the list is in external memory, and the request outlives this call. */
    const char *stored = load->state.sheet_urls + load->state.sheet_offsets[load->sheet_next++];
    size_t len = strnlen(stored, sizeof(load->sheet_url) - 1u);
    memcpy(load->sheet_url, stored, len);
    load->sheet_url[len] = '\0';
    const char *url = load->sheet_url;
    const char *headers[] = {"User-Agent", BROWSER_PAGE_USER_AGENT};
    bruce_http_request_t request = {
        .url = url,
        .method = "GET",
        .headers = headers,
        .header_count = 1,
        /* Read past this, the request ends and the stylesheet counts as far as it got. */
        .max_response_bytes = load->sheet_bytes < load->css_left ? load->sheet_bytes : load->css_left,
        .stream = true,
    };
    if (http__request_start(&request, &load->css_job) != BRUCE_OK) return; /* Skipped: the page shows without it. */
    load->css_active = true;
    load->sheet_read = 0;
    load->sheet_rules = browser_css__kept(load->state.css);
    browser_css__begin_sheet(load->state.css);
}

static bool browser_page__read_sheet(browser_page_load_t *load, char *chunk) {
    size_t len = 0;
    int status = 0;
    bruce_result_t result = http__request_read(load->css_job, chunk, BROWSER_PAGE_READ_CHUNK, &len, &status);
    if (result == BRUCE_ERR_BUSY) return false;
    if (result != BRUCE_OK || len == 0 || status >= 400) {
        if (result != BRUCE_OK || len == 0) load->css_active = false; /* The job is over and forgotten. */
        browser_page__end_sheet(load);
        return true;
    }
    load->css_left = len < load->css_left ? load->css_left - len : 0;
    browser_css__feed(load->state.css, chunk, len);
    if (load->sheet_read != SIZE_MAX) {
        if (browser_css__kept(load->state.css) != load->sheet_rules) load->sheet_read = SIZE_MAX; /* It's useful: read it all. */
        else if ((load->sheet_read += len) >= BROWSER_PAGE_SHEET_IDLE_BYTES) browser_page__end_sheet(load);
    }
    return true;
}

/* One piece of work; false when it is waiting on the network. */
static bool browser_page__work(browser_page_load_t *load, char *chunk) {
    if (load->css_active) {
        if (!load->html_done && load->hold_len + BROWSER_PAGE_READ_CHUNK > load->hold_max) {
            /* The stylesheet takes too long to come: show the page without it. */
            browser_page__stop_sheets(load);
            return true;
        }
        bool progress = browser_page__read_sheet(load, chunk);
        if (!load->html_done && browser_page__read_html(load, chunk, true)) progress = true;
        return progress;
    }
    if (load->sheet_next < load->state.sheet_count) {
        browser_page__start_sheet(load);
        return true;
    }
    if (load->hold_pos < load->hold_len) {
        size_t len = load->hold_len - load->hold_pos;
        if (len > BROWSER_PAGE_READ_CHUNK) len = BROWSER_PAGE_READ_CHUNK;
        size_t used = 0;
        (void)html__parser_feed_partial(load->state.parser, load->hold + load->hold_pos, len, &used);
        load->hold_pos += used;
        if (load->hold_pos >= load->hold_len) load->hold_pos = load->hold_len = 0;
        return true;
    }
    if (load->html_done) {
        load->result = load->html_result;
        browser_page__finish(load);
        return true;
    }
    return browser_page__read_html(load, chunk, false);
}

bruce_result_t
browser_page__load_step(browser_page_load_t *load, int *out_status_code, size_t *out_received) {
    if (load == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    char chunk[BROWSER_PAGE_READ_CHUNK];
    for (int i = 0; i < BROWSER_PAGE_READS_PER_STEP && !load->done; ++i) {
        if (!browser_page__work(load, chunk)) break;
    }
    if (out_status_code != NULL) *out_status_code = load->status_code;
    if (out_received != NULL) *out_received = load->received;
    return load->done ? load->result : BRUCE_ERR_BUSY;
}

void browser_page__load_end(browser_page_load_t *load) {
    if (load == NULL) return;
    if (load->css_active) http__request_cancel(load->css_job);
    if (!load->done) {
        http__request_cancel(load->job);
        browser_page__finish(load);
    }
    browser_page__free_state(&load->state);
    if (load->hold != NULL) (void)memory__external_free(load->hold);
    memory__free(load);
}
