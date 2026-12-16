#pragma once

/*
 * A small CSS engine for the browser: it reads stylesheets as they stream in
 * and answers "which of the few properties Bruce can draw apply to this
 * element".
 *
 * Supported:
 *   - Properties: display (none / inline / block), color, background-color
 *     (and the color in `background`), text-align, font-size, font-weight.
 *     Everything else is skipped while parsing, so it costs no memory.
 *   - Selectors: tag, .class, #id, *, :root, :where()/:is() of one compound,
 *     and the descendant and child (>) combinators. A selector using anything
 *     else (attributes, :hover, ::before, +, ~, ...) never matches.
 *   - @media (width/height ranges, orientation, prefers-color-scheme) and
 *     @layer; other at-rules are skipped.
 *   - var() with custom properties declared on :root, html or :host.
 *   - Colors: #hex, rgb(), hsl(), oklch(), the common names.
 *   - !important and specificity, with UA rules below author rules.
 *
 * Rules live in external memory (PSRAM, or swap) and only for as long as the
 * page loads: browser_page.c resolves each element's style while parsing and
 * keeps just the result.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

/* Colors are 0xFFRRGGBB; these two are the only other values. */
#define BROWSER_CSS_TRANSPARENT 0u
#define BROWSER_CSS_INHERIT 1u

#define BROWSER_CSS_PROP_DISPLAY (1u << 0)
#define BROWSER_CSS_PROP_COLOR (1u << 1)
#define BROWSER_CSS_PROP_BACKGROUND (1u << 2)
#define BROWSER_CSS_PROP_ALIGN (1u << 3)
#define BROWSER_CSS_PROP_FONT_SIZE (1u << 4)
#define BROWSER_CSS_PROP_WEIGHT (1u << 5)
#define BROWSER_CSS_PROP_VISIBILITY (1u << 6)
/* clip or clip-path that leaves nothing to see: text only for screen readers. */
#define BROWSER_CSS_PROP_CLIP (1u << 7)

typedef enum {
    BROWSER_CSS_DISPLAY_NONE = 1,
    BROWSER_CSS_DISPLAY_INLINE,
    BROWSER_CSS_DISPLAY_BLOCK,
} browser_css_display_t;

typedef enum {
    BROWSER_CSS_ALIGN_LEFT = 1,
    BROWSER_CSS_ALIGN_CENTER,
    BROWSER_CSS_ALIGN_RIGHT,
} browser_css_align_t;

typedef enum {
    BROWSER_CSS_SIZE_PX = 0,
    BROWSER_CSS_SIZE_EM,  /* Times the parent's size; also %, smaller, larger and inherit. */
    BROWSER_CSS_SIZE_REM, /* Times the root size, 16 px. */
} browser_css_size_unit_t;

/* The declarations of one rule, or the result of a cascade: only the
 * properties in `set` hold a value. */
typedef struct {
    uint8_t set;       /* BROWSER_CSS_PROP_* */
    uint8_t important; /* BROWSER_CSS_PROP_* declared !important */
    uint8_t author;    /* Cascade result only: BROWSER_CSS_PROP_* that came from the page, not the UA sheet. */
    /* Cascade result only: an @media rule for a wider screen than this one
     * would show the element (display other than none). */
    uint8_t wide_display;
    uint8_t hidden;  /* BROWSER_CSS_PROP_VISIBILITY: visibility:hidden, else visible. */
    uint8_t clipped; /* BROWSER_CSS_PROP_CLIP: nothing of it shows. */
    uint8_t display;   /* browser_css_display_t */
    uint8_t align;     /* browser_css_align_t */
    uint8_t bold;
    uint8_t font_size_unit; /* browser_css_size_unit_t */
    uint16_t late; /* Stored rule only: one-based index of variable-dependent colors. */
    float font_size;
    uint32_t color;
    uint32_t background;
} browser_css_decl_t;

/* An element as selectors see it. Its class hashes are
 * class_pool[class_offset .. class_offset + class_count). */
typedef struct {
    uint32_t tag; /* browser_css__hash() of the lowercase tag name. */
    uint32_t id;  /* Hash of the id attribute, 0 for none. */
    uint16_t class_offset;
    uint8_t class_count;
    bool root;      /* The <html> element. */
    uint16_t index; /* Position among its parent's elements, from 1, for :nth-child(). */
} browser_css_element_t;

typedef struct browser_css browser_css_t;

/* Creates an engine with the built-in UA sheet already loaded. The viewport
 * size, in CSS px, is what @media queries test. */
bruce_result_t browser_css__create(int viewport_width, int viewport_height, browser_css_t **out_css);
void browser_css__destroy(browser_css_t *css);

/* Starts, feeds and ends one stylesheet. Text may come in pieces of any size. */
void browser_css__begin_sheet(browser_css_t *css);
void browser_css__feed(browser_css_t *css, const char *text, size_t len);
void browser_css__end_sheet(browser_css_t *css);

/* Rules and custom properties kept so far, of all sheets: grows while a sheet gives something. */
size_t browser_css__kept(const browser_css_t *css);

/* True when a media attribute (or @media prelude) applies; empty matches. */
bool browser_css__media_matches(const browser_css_t *css, const char *media, size_t len);

/* Parses a style="" attribute. */
void browser_css__parse_inline(browser_css_t *css, const char *style, size_t len, browser_css_decl_t *out_decl);

/* The cascaded declarations for elements[count - 1], whose ancestors are
 * elements[0 .. count - 2] (outermost first). `inline_decl` may be NULL. */
void browser_css__cascade(
    const browser_css_t *css, const browser_css_element_t *elements, size_t count, const uint32_t *class_pool,
    const browser_css_decl_t *inline_decl, browser_css_decl_t *out_decl
);

/* FNV-1a, never 0. Tag names must already be lowercase. */
uint32_t browser_css__hash(const char *text, size_t len);
