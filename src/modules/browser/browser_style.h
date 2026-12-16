#pragma once

/*
 * The open elements of the page being parsed and the style each one ends up
 * with: browser_page.c pushes and pops elements as core_sdk/html.h reports
 * their tags, and browser_css.h supplies the matching rules.
 *
 * HTML in the wild leaves tags unclosed, so an end tag closes the nearest
 * open element with its name (and everything opened inside it), and a few
 * start tags close the element before them the way browsers do: a new <li>
 * closes the previous <li>, a block closes an open <p>, and so on.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "browser_css.h"
#include "core_sdk/html.h"
#include "core_sdk/result.h"

typedef struct {
    uint32_t color;           /* 0xFFRRGGBB from the page, or 0 for the theme's color. */
    uint32_t background;      /* This element's own background, 0 for none. */
    uint32_t text_background; /* Drawn behind its text: from the nearest inline element with a background. */
    uint32_t backdrop;        /* What the text sits on: the nearest background of it or an ancestor, 0 for the theme's. */
    float font_px;
    bool font_author; /* font_px comes from the page's CSS, not only from the built-in sizes. */
    bool bold;
    uint8_t align;   /* browser_css_align_t, 0 for left. */
    uint8_t display; /* browser_css_display_t. */
    bool hidden;     /* Not shown: `gone` or `invisible`. */
    bool gone;       /* display:none here or on an ancestor. */
    bool invisible;  /* visibility:hidden, which a child can undo. */
    bool in_nav;     /* Inside a <nav>. */
} browser_style_computed_t;

typedef struct {
    uint32_t tag; /* browser_css__hash() of the tag name. */
    browser_style_computed_t computed;
    /* A block level element whose tag core_sdk/html.h treats as inline (a
     * <span>, an <a> with display:block, ...): the page breaks the line for it. */
    bool needs_break;
    /* Set by the page: what it added to the document for this element, to undo when it closes. */
    bool block_open;
    bool break_added;
    uint8_t nav_group; /* Menu to restore when this element closes. */
    bool table; /* A <table> the page counts in its table depth. */
} browser_style_entry_t;

typedef struct browser_style browser_style_t;

bruce_result_t browser_style__create(browser_css_t *css, browser_style_t **out_style);
void browser_style__destroy(browser_style_t *style);

bool browser_style__top_is(const browser_style_t *style, size_t from_top, const char *tag);

/* How many open elements a start tag `tag` closes first (see the file comment). */
size_t browser_style__implicit_closes(const browser_style_t *style, const char *tag, size_t len);

/* How many open elements the end tag `tag` closes; 0 when none has that name. */
size_t browser_style__closes(const browser_style_t *style, const char *tag, size_t len);

/* Opens the element of a BRUCE_HTML_EVENT_ELEMENT_START and returns it. */
browser_style_entry_t *browser_style__push(browser_style_t *style, const bruce_html_event_t *event);

/* Closes the innermost open element; returns a copy of it. */
browser_style_entry_t browser_style__pop(browser_style_t *style);

/* How many elements are open. */
size_t browser_style__open_count(const browser_style_t *style);

/* The innermost open element's style, or the page defaults. */
const browser_style_computed_t *browser_style__current(const browser_style_t *style);

/* True when the tag name is <html> or <body>, whose background is the page's. */
bool browser_style__is_page_element(uint32_t tag);
