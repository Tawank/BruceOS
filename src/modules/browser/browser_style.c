#include "browser_style.h"

#include <string.h>

#include "core_sdk/memory.h"

/* Open elements tracked; deeper ones share the style of the deepest tracked one. */
#define BROWSER_STYLE_DEPTH_MAX 48
/* Class hashes of all open elements together. */
#define BROWSER_STYLE_CLASS_POOL 512
#define BROWSER_STYLE_CLASSES_MAX 32
/* How far up an end tag looks for its element before it is ignored as stray. */
#define BROWSER_STYLE_CLOSE_SEARCH 12
#define BROWSER_STYLE_ROOT_FONT_PX 16.0f

/* Shown as blocks unless the CSS says otherwise. */
static const char *const BLOCK_TAGS[] = {
    "html", "body", "div", "p", "h1", "h2", "h3", "h4", "h5", "h6", "ul", "ol", "li", "dl", "dt", "dd", "table",
    "tr", "td", "th", "thead", "tbody", "tfoot", "caption", "section", "article", "header", "footer", "nav",
    "main", "aside", "blockquote", "pre", "figure", "figcaption", "address", "center", "details", "summary",
    "form", "fieldset", "legend", "hr", "menu",
};

/* Tags whose end core_sdk/html.h already breaks the line for (its html_tags.c). */
static const char *const PARSER_BLOCK_TAGS[] = {
    "p", "div", "li", "tr", "table", "ul", "ol", "blockquote", "header", "footer", "section", "main", "article",
    "nav", "dl", "dt", "dd", "form", "td", "th", "h1", "h2", "h3", "h4", "h5", "h6", "hr", "br", "img",
};

/* Start tags that close an open <p>. */
static const char *const CLOSES_P_TAGS[] = {
    "p", "div", "ul", "ol", "dl", "table", "pre", "blockquote", "section", "article", "header", "footer", "nav",
    "main", "aside", "form", "h1", "h2", "h3", "h4", "h5", "h6", "hr", "figure", "address", "fieldset", "details",
};

#define BROWSER_STYLE_COUNT(array) (sizeof(array) / sizeof((array)[0]))

struct browser_style {
    browser_css_t *css;
    browser_css_element_t elements[BROWSER_STYLE_DEPTH_MAX];
    browser_style_entry_t entries[BROWSER_STYLE_DEPTH_MAX];
    size_t depth;
    size_t overflow; /* Elements open past BROWSER_STYLE_DEPTH_MAX. */
    /* children[d]: elements opened so far inside the open element d-1 (d = 0: at the top). */
    uint16_t children[BROWSER_STYLE_DEPTH_MAX + 1];
    browser_style_entry_t scratch;
    uint32_t class_pool[BROWSER_STYLE_CLASS_POOL];
    size_t class_count;
    browser_style_computed_t defaults;

    uint32_t block_tags[BROWSER_STYLE_COUNT(BLOCK_TAGS)];
    uint32_t parser_block_tags[BROWSER_STYLE_COUNT(PARSER_BLOCK_TAGS)];
    uint32_t closes_p_tags[BROWSER_STYLE_COUNT(CLOSES_P_TAGS)];
};

static void browser_style__hash_names(const char *const *names, size_t count, uint32_t *out) {
    for (size_t i = 0; i < count; ++i) out[i] = browser_css__hash(names[i], strlen(names[i]));
}

static bool browser_style__in(const uint32_t *hashes, size_t count, uint32_t tag) {
    for (size_t i = 0; i < count; ++i) {
        if (hashes[i] == tag) return true;
    }
    return false;
}

static uint32_t browser_style__tag_hash(const char *tag, size_t len) { return browser_css__hash(tag, len); }

bool browser_style__is_page_element(uint32_t tag) {
    return tag == browser_css__hash("html", 4) || tag == browser_css__hash("body", 4);
}

bruce_result_t browser_style__create(browser_css_t *css, browser_style_t **out_style) {
    if (out_style == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    browser_style_t *style = memory__calloc(1, sizeof(*style));
    if (style == NULL) return BRUCE_ERR_NO_MEMORY;
    style->css = css;
    style->defaults = (browser_style_computed_t){
        .font_px = BROWSER_STYLE_ROOT_FONT_PX,
        .display = BROWSER_CSS_DISPLAY_BLOCK,
    };
    browser_style__hash_names(BLOCK_TAGS, BROWSER_STYLE_COUNT(BLOCK_TAGS), style->block_tags);
    browser_style__hash_names(PARSER_BLOCK_TAGS, BROWSER_STYLE_COUNT(PARSER_BLOCK_TAGS), style->parser_block_tags);
    browser_style__hash_names(CLOSES_P_TAGS, BROWSER_STYLE_COUNT(CLOSES_P_TAGS), style->closes_p_tags);
    *out_style = style;
    return BRUCE_OK;
}

void browser_style__destroy(browser_style_t *style) { memory__free(style); }

size_t browser_style__open_count(const browser_style_t *style) { return style->depth + style->overflow; }

const browser_style_computed_t *browser_style__current(const browser_style_t *style) {
    if (style->depth == 0) return &style->defaults;
    return &style->entries[style->depth - 1].computed;
}

static bool browser_style__top_is(const browser_style_t *style, size_t from_top, const char *tag) {
    if (style->overflow > 0 || style->depth <= from_top) return false;
    return style->entries[style->depth - 1 - from_top].tag == browser_css__hash(tag, strlen(tag));
}

size_t browser_style__implicit_closes(const browser_style_t *style, const char *tag, size_t len) {
    uint32_t hash = browser_style__tag_hash(tag, len);
    if (hash == browser_css__hash("li", 2)) return browser_style__top_is(style, 0, "li") ? 1 : 0;
    if (hash == browser_css__hash("dt", 2) || hash == browser_css__hash("dd", 2)) {
        return browser_style__top_is(style, 0, "dt") || browser_style__top_is(style, 0, "dd") ? 1 : 0;
    }
    if (hash == browser_css__hash("option", 6)) return browser_style__top_is(style, 0, "option") ? 1 : 0;
    if (hash == browser_css__hash("td", 2) || hash == browser_css__hash("th", 2)) {
        return browser_style__top_is(style, 0, "td") || browser_style__top_is(style, 0, "th") ? 1 : 0;
    }
    if (hash == browser_css__hash("tr", 2)) {
        bool cell = browser_style__top_is(style, 0, "td") || browser_style__top_is(style, 0, "th");
        if (cell) return browser_style__top_is(style, 1, "tr") ? 2 : 1;
        return browser_style__top_is(style, 0, "tr") ? 1 : 0;
    }
    if (browser_style__in(style->closes_p_tags, BROWSER_STYLE_COUNT(CLOSES_P_TAGS), hash)) {
        return browser_style__top_is(style, 0, "p") ? 1 : 0;
    }
    return 0;
}

size_t browser_style__closes(const browser_style_t *style, const char *tag, size_t len) {
    if (style->overflow > 0) return 1;
    uint32_t hash = browser_style__tag_hash(tag, len);
    for (size_t k = 0; k < style->depth && k < BROWSER_STYLE_CLOSE_SEARCH; ++k) {
        if (style->entries[style->depth - 1 - k].tag == hash) return k + 1;
    }
    return 0;
}

static float browser_style__font_px(const browser_css_decl_t *decl, float parent_px) {
    switch (decl->font_size_unit) {
    case BROWSER_CSS_SIZE_EM: return parent_px * decl->font_size;
    case BROWSER_CSS_SIZE_REM: return BROWSER_STYLE_ROOT_FONT_PX * decl->font_size;
    default: return decl->font_size;
    }
}

static void browser_style__compute(
    const browser_style_t *style, uint32_t tag, const browser_css_decl_t *decl, const browser_style_computed_t *parent,
    browser_style_entry_t *entry
) {
    browser_style_computed_t *c = &entry->computed;
    bool block_tag = browser_style__in(style->block_tags, BROWSER_STYLE_COUNT(BLOCK_TAGS), tag);
    c->display = (decl->set & BROWSER_CSS_PROP_DISPLAY) != 0 ? decl->display
                 : block_tag                                  ? BROWSER_CSS_DISPLAY_BLOCK
                                                              : BROWSER_CSS_DISPLAY_INLINE;
    c->in_nav = parent->in_nav || tag == browser_css__hash("nav", 3);
    if (c->in_nav && c->display == BROWSER_CSS_DISPLAY_NONE && (decl->author & BROWSER_CSS_PROP_DISPLAY) != 0 &&
        decl->wide_display) {
        /* A menu shown only on wide screens, in place of a button that needs
         * JavaScript to open it on narrow ones: Bruce runs none, so keep it.
         * Menus hidden until hovered or opened stay hidden. */
        c->display = block_tag ? BROWSER_CSS_DISPLAY_BLOCK : BROWSER_CSS_DISPLAY_INLINE;
    }
    c->gone = parent->gone || c->display == BROWSER_CSS_DISPLAY_NONE ||
              ((decl->set & BROWSER_CSS_PROP_CLIP) != 0 && decl->clipped);
    c->invisible = (decl->set & BROWSER_CSS_PROP_VISIBILITY) != 0 ? decl->hidden != 0 : parent->invisible;
    c->hidden = c->gone || c->invisible;

    c->color = parent->color;
    if ((decl->set & BROWSER_CSS_PROP_COLOR) != 0 && decl->color != BROWSER_CSS_INHERIT &&
        decl->color != BROWSER_CSS_TRANSPARENT) {
        c->color = decl->color;
    } else if (tag == browser_css__hash("a", 1) && (decl->set & BROWSER_CSS_PROP_COLOR) == 0) {
        c->color = 0; /* A link the page doesn't color keeps the theme's link color, as browsers keep theirs. */
    }

    c->font_px = parent->font_px;
    c->font_author = parent->font_author;
    if ((decl->set & BROWSER_CSS_PROP_FONT_SIZE) != 0) {
        c->font_px = browser_style__font_px(decl, parent->font_px);
        if ((decl->author & BROWSER_CSS_PROP_FONT_SIZE) != 0) c->font_author = true;
    }
    c->bold = (decl->set & BROWSER_CSS_PROP_WEIGHT) != 0 ? decl->bold != 0 : parent->bold;
    c->align = (decl->set & BROWSER_CSS_PROP_ALIGN) != 0 ? decl->align : parent->align;

    c->background = 0;
    if ((decl->set & BROWSER_CSS_PROP_BACKGROUND) != 0 && decl->background != BROWSER_CSS_TRANSPARENT &&
        decl->background != BROWSER_CSS_INHERIT) {
        c->background = decl->background;
    }
    if (c->display == BROWSER_CSS_DISPLAY_INLINE) {
        c->text_background = c->background != 0 ? c->background : parent->text_background;
    } else {
        c->text_background = 0;
    }
    c->backdrop = c->background != 0 ? c->background : parent->backdrop;

    entry->needs_break =
        c->display == BROWSER_CSS_DISPLAY_BLOCK &&
        !browser_style__in(style->parser_block_tags, BROWSER_STYLE_COUNT(PARSER_BLOCK_TAGS), tag) &&
        !browser_style__is_page_element(tag);
}

/* Hashes each space-separated class into the pool; returns how many fit. */
static uint8_t browser_style__add_classes(browser_style_t *style, const char *classes, size_t len) {
    uint8_t count = 0;
    size_t i = 0;
    while (i < len && count < BROWSER_STYLE_CLASSES_MAX && style->class_count < BROWSER_STYLE_CLASS_POOL) {
        while (i < len && (classes[i] == ' ' || classes[i] == '\t' || classes[i] == '\n' || classes[i] == '\r')) i++;
        size_t start = i;
        while (i < len && classes[i] != ' ' && classes[i] != '\t' && classes[i] != '\n' && classes[i] != '\r') i++;
        if (i > start) {
            style->class_pool[style->class_count++] = browser_css__hash(classes + start, i - start);
            count++;
        }
    }
    return count;
}

browser_style_entry_t *browser_style__push(browser_style_t *style, const bruce_html_event_t *event) {
    const browser_style_computed_t *parent = browser_style__current(style);
    uint32_t tag = browser_style__tag_hash(event->text, event->text_len);
    if (style->depth >= BROWSER_STYLE_DEPTH_MAX || style->overflow > 0) {
        style->overflow++;
        /* Untracked: it looks like its parent and adds no block or break of its own. */
        style->scratch = (browser_style_entry_t){.tag = tag, .computed = *parent};
        style->scratch.computed.background = 0;
        return &style->scratch;
    }

    browser_css_element_t *element = &style->elements[style->depth];
    *element = (browser_css_element_t){
        .tag = tag,
        .id = event->alt_len > 0 ? browser_css__hash(event->alt, event->alt_len) : 0,
        .class_offset = (uint16_t)style->class_count,
        .root = tag == browser_css__hash("html", 4),
        .index = style->children[style->depth] < UINT16_MAX ? ++style->children[style->depth] : UINT16_MAX,
    };
    style->children[style->depth + 1] = 0;
    element->class_count = browser_style__add_classes(style, event->class_name, event->class_name_len);

    browser_css_decl_t inline_decl;
    browser_css__parse_inline(style->css, event->style, event->style_len, &inline_decl);
    browser_css_decl_t decl;
    browser_css__cascade(style->css, style->elements, style->depth + 1, style->class_pool, &inline_decl, &decl);
    if (event->hidden) {
        /* The hidden attribute. Pages keep it winning with [hidden]{display:none!important}. */
        decl.set |= BROWSER_CSS_PROP_DISPLAY;
        decl.author &= (uint8_t)~BROWSER_CSS_PROP_DISPLAY;
        decl.display = BROWSER_CSS_DISPLAY_NONE;
    }

    browser_style_entry_t *entry = &style->entries[style->depth];
    *entry = (browser_style_entry_t){.tag = tag};
    browser_style__compute(style, tag, &decl, parent, entry);
    style->depth++;
    return entry;
}

browser_style_entry_t browser_style__pop(browser_style_t *style) {
    if (style->overflow > 0) {
        style->overflow--;
        browser_style_entry_t entry = style->scratch;
        entry.block_open = entry.break_added = entry.table = false;
        return entry;
    }
    if (style->depth == 0) return (browser_style_entry_t){.computed = style->defaults};
    style->depth--;
    style->class_count = style->elements[style->depth].class_offset;
    return style->entries[style->depth];
}
