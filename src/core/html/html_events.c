#include <string.h>
#include <strings.h>

#include "html_internal.h"

/*
 * What a completed tag means: resolving/reporting links and images,
 * headings, and block breaks -- html_parser.c's byte-level state machine
 * hands off here via html__handle_tag_end() once it has a full tag name and
 * attribute set. See html_parser.c for the tokenizer itself.
 */

static bool html__attr_is(const bruce_html_parser_t *p, const char *name) {
    size_t len = strlen(name);
    return p->attr_name_len == len && memcmp(p->attr_name, name, len) == 0;
}

static void html__copy_attr(const bruce_html_parser_t *p, char *dest, size_t capacity, size_t *out_len) {
    size_t len = p->attr_value_len < capacity - 1u ? p->attr_value_len : capacity - 1u;
    memcpy(dest, p->attr_value, len);
    dest[len] = '\0';
    if (out_len != NULL) *out_len = len;
}

/* The attributes only element events report: class, style, and a <link>'s rel and media. */
static void html__finalize_element_attr(bruce_html_parser_t *p) {
    if (html__attr_is(p, "class")) html__copy_attr(p, p->class_value, sizeof(p->class_value), &p->class_len);
    else if (html__attr_is(p, "style")) html__copy_attr(p, p->style_value, sizeof(p->style_value), &p->style_len);
    else if (html__attr_is(p, "rel")) html__copy_attr(p, p->rel_value, sizeof(p->rel_value), NULL);
    else if (html__attr_is(p, "media")) html__copy_attr(p, p->media_value, sizeof(p->media_value), NULL);
    else if (html__attr_is(p, "hidden")) p->hidden_attr = true;
}

void html__end_valueless_attr(bruce_html_parser_t *p) {
    if (p->report_elements && html__attr_is(p, "hidden")) p->hidden_attr = true;
    p->attr_name_len = 0;
}

void html__finalize_attr(bruce_html_parser_t *p) {
    char *dest = NULL;
    size_t *dest_len = NULL;
    bool *dest_has = NULL;
    if (p->attr_name_len == 4 && memcmp(p->attr_name, "href", 4) == 0) {
        dest = p->href_value;
        dest_len = &p->href_len;
        dest_has = &p->has_href;
    } else if (p->attr_name_len == 3 && memcmp(p->attr_name, "src", 3) == 0) {
        dest = p->src_value;
        dest_len = &p->src_len;
        dest_has = &p->has_src;
    } else if (p->attr_name_len == 3 && memcmp(p->attr_name, "alt", 3) == 0) {
        dest = p->alt_value;
        dest_len = &p->alt_len;
        dest_has = &p->has_alt;
    } else if (p->attr_name_len == 2 && memcmp(p->attr_name, "id", 2) == 0) {
        dest = p->id_value;
        dest_len = &p->id_len;
        dest_has = &p->has_id;
    }
    if (dest != NULL) {
        memcpy(dest, p->attr_value, p->attr_value_len);
        dest[p->attr_value_len] = '\0';
        *dest_len = p->attr_value_len;
        *dest_has = true;
    } else if (p->report_elements) {
        html__finalize_element_attr(p);
    }
    p->attr_name_len = 0;
    p->attr_value_len = 0;
}

/* Resolves `raw` against the parser's base URL when it has one; with no base
 * URL, `raw` is reported exactly as written (see core_sdk/html.h). Returns
 * NULL when there is a base URL but resolution against it fails (e.g. a
 * malformed relative reference), so the caller should drop the event. */
static const char *html__resolve_or_pass_through(bruce_html_parser_t *p, const char *raw) {
    if (!p->has_base_url) return raw;
    if (html__resolve_url(p->base_url, raw, p->resolved_url, sizeof(p->resolved_url))) return p->resolved_url;
    return NULL;
}

static void html__emit_link_start(bruce_html_parser_t *p) {
    if (!p->has_href) return;
    const char *url = html__resolve_or_pass_through(p, p->href_value);
    if (url == NULL) return;
    html__flush_text(p);
    bruce_html_event_t event = {0};
    event.type = BRUCE_HTML_EVENT_LINK_START;
    event.text = url;
    event.text_len = strlen(url);
    html__emit(p, &event);
    p->in_link = true;
}

static void html__emit_image(bruce_html_parser_t *p) {
    if (!p->has_src) return;
    const char *url = html__resolve_or_pass_through(p, p->src_value);
    if (url == NULL) return;
    html__flush_text(p);
    bruce_html_event_t event = {0};
    event.type = BRUCE_HTML_EVENT_IMAGE;
    event.text = url;
    event.text_len = strlen(url);
    if (p->has_alt) {
        event.alt = p->alt_value;
        event.alt_len = p->alt_len;
    }
    html__emit(p, &event);
}

static bool html__is_heading(html_tag_id_t tag, int *out_level) {
    switch (tag) {
    case HTML_TAG_H1: *out_level = 1; return true;
    case HTML_TAG_H2: *out_level = 2; return true;
    case HTML_TAG_H3: *out_level = 3; return true;
    case HTML_TAG_H4: *out_level = 4; return true;
    case HTML_TAG_H5: *out_level = 5; return true;
    case HTML_TAG_H6: *out_level = 6; return true;
    default: return false;
    }
}

static bool html__is_landmark(html_tag_id_t tag, bruce_html_landmark_t *out_landmark) {
    switch (tag) {
    case HTML_TAG_MAIN: *out_landmark = BRUCE_HTML_LANDMARK_MAIN; return true;
    case HTML_TAG_ARTICLE: *out_landmark = BRUCE_HTML_LANDMARK_ARTICLE; return true;
    case HTML_TAG_NAV: *out_landmark = BRUCE_HTML_LANDMARK_NAV; return true;
    case HTML_TAG_FOOTER: *out_landmark = BRUCE_HTML_LANDMARK_FOOTER; return true;
    default: return false;
    }
}

static const char *html__rawtext_name_for(html_tag_id_t tag, size_t *out_len) {
    if (tag == HTML_TAG_SCRIPT) {
        *out_len = 6;
        return "script";
    }
    if (tag == HTML_TAG_STYLE) {
        *out_len = 5;
        return "style";
    }
    return NULL;
}

/* Elements that never have content or an end tag. */
static bool html__is_void(const bruce_html_parser_t *p) {
    static const char *const VOID_TAGS[] = {
        "area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr",
    };
    for (size_t i = 0; i < sizeof(VOID_TAGS) / sizeof(VOID_TAGS[0]); ++i) {
        size_t len = strlen(VOID_TAGS[i]);
        if (p->tag_name_len == len && memcmp(p->tag_name, VOID_TAGS[i], len) == 0) return true;
    }
    return false;
}

/* True when space-separated `list` holds `word`, ignoring case. */
static bool html__has_word(const char *list, const char *word) {
    size_t word_len = strlen(word);
    const char *s = list;
    while (*s != '\0') {
        while (*s == ' ' || *s == '\t' || *s == '\n') s++;
        const char *start = s;
        while (*s != '\0' && *s != ' ' && *s != '\t' && *s != '\n') s++;
        if ((size_t)(s - start) == word_len && strncasecmp(start, word, word_len) == 0) return true;
    }
    return false;
}

static void html__emit_element(bruce_html_parser_t *p, bruce_html_event_type_t type, bool is_void) {
    html__flush_text(p);
    bruce_html_event_t event = {0};
    event.type = type;
    event.text = p->tag_name;
    event.text_len = p->tag_name_len;
    if (type == BRUCE_HTML_EVENT_ELEMENT_START) {
        event.value = is_void;
        if (p->has_id) {
            event.alt = p->id_value;
            event.alt_len = p->id_len;
        }
        event.class_name = p->class_value;
        event.class_name_len = p->class_len;
        event.style = p->style_value;
        event.style_len = p->style_len;
        event.media = p->media_value;
        event.media_len = strlen(p->media_value);
        event.hidden = p->hidden_attr;
    }
    html__emit(p, &event);
}

static void html__emit_stylesheet(bruce_html_parser_t *p) {
    if (!p->has_href || !html__has_word(p->rel_value, "stylesheet") || html__has_word(p->rel_value, "alternate")) {
        return;
    }
    const char *url = html__resolve_or_pass_through(p, p->href_value);
    if (url == NULL) return;
    bruce_html_event_t event = {0};
    event.type = BRUCE_HTML_EVENT_STYLESHEET;
    event.text = url;
    event.text_len = strlen(url);
    event.media = p->media_value;
    event.media_len = strlen(p->media_value);
    html__emit(p, &event);
}

html_parser_state_t html__handle_tag_end(bruce_html_parser_t *p) {
    html_parser_state_t next = HTML_PS_TEXT;
    int heading_level = 0;
    bruce_html_landmark_t landmark;
    bool is_void = !p->tag_is_closing && (p->self_closing || html__is_void(p));

    if (p->report_elements && !p->tag_is_closing) {
        html__emit_element(p, BRUCE_HTML_EVENT_ELEMENT_START, is_void);
        if (p->tag_name_len == 4 && memcmp(p->tag_name, "link", 4) == 0) html__emit_stylesheet(p);
    }

    if (!p->tag_is_closing) {
        if (p->has_id && p->id_len > 0) {
            html__flush_text(p);
            bruce_html_event_t event = {0};
            event.type = BRUCE_HTML_EVENT_ANCHOR;
            event.text = p->id_value;
            event.text_len = p->id_len;
            html__emit(p, &event);
        }
        if (p->current_tag == HTML_TAG_A) {
            html__emit_link_start(p);
        } else if (p->current_tag == HTML_TAG_IMG) {
            html__emit_image(p);
        } else if (p->current_tag == HTML_TAG_BR) {
            html__break(p, BRUCE_HTML_EVENT_LINE_BREAK);
        } else if (p->current_tag == HTML_TAG_HR) {
            html__break(p, BRUCE_HTML_EVENT_PARAGRAPH_BREAK);
        } else if (p->current_tag == HTML_TAG_TITLE) {
            p->in_title = true;
            p->title_len = 0;
            p->last_was_space = true;
        } else if (html__is_heading(p->current_tag, &heading_level)) {
            p->heading_level = heading_level;
            html__flush_text(p);
            bruce_html_event_t event = {0};
            event.type = BRUCE_HTML_EVENT_HEADING_START;
            event.value = heading_level;
            html__emit(p, &event);
        } else if (html__is_landmark(p->current_tag, &landmark)) {
            html__flush_text(p);
            bruce_html_event_t event = {0};
            event.type = BRUCE_HTML_EVENT_LANDMARK_START;
            event.value = landmark;
            html__emit(p, &event);
        } else if (p->current_tag == HTML_TAG_LIST) {
            if (p->list_depth < 255) p->list_depth++; /* Clamp: malformed/unbalanced markup shouldn't drift forever. */
        } else if (p->current_tag == HTML_TAG_LIST_ITEM) {
            html__flush_text(p);
            bruce_html_event_t event = {0};
            event.type = BRUCE_HTML_EVENT_LIST_ITEM_START;
            event.value = p->list_depth;
            html__emit(p, &event);
        } else {
            size_t rawtext_len = 0;
            const char *rawtext_name = html__rawtext_name_for(p->current_tag, &rawtext_len);
            if (rawtext_name != NULL) {
                is_void = false; /* Its end tag is matched by the raw-text state, which reports it. */
                p->rawtext_report = p->report_elements && p->current_tag == HTML_TAG_STYLE;
                next = HTML_PS_RAWTEXT;
                p->rawtext_end_tag = rawtext_name;
                p->rawtext_end_tag_len = rawtext_len;
                p->rawtext_match_pos = 0;
                p->rawtext_closing = false;
            }
        }
    } else {
        if (p->current_tag == HTML_TAG_A) {
            if (p->in_link) {
                html__flush_text(p);
                bruce_html_event_t event = {0};
                event.type = BRUCE_HTML_EVENT_LINK_END;
                html__emit(p, &event);
                p->in_link = false;
            }
        } else if (p->current_tag == HTML_TAG_TITLE) {
            if (p->in_title) {
                bruce_html_event_t event = {0};
                event.type = BRUCE_HTML_EVENT_TITLE;
                event.text = p->title_buffer;
                event.text_len = p->title_len;
                html__emit(p, &event);
                p->in_title = false;
                p->last_was_space = true;
            }
        } else if (html__is_heading(p->current_tag, &heading_level)) {
            html__flush_text(p);
            bruce_html_event_t event = {0};
            event.type = BRUCE_HTML_EVENT_HEADING_END;
            html__emit(p, &event);
            p->heading_level = 0;
            html__break(p, BRUCE_HTML_EVENT_PARAGRAPH_BREAK);
        } else if (p->current_tag == HTML_TAG_LIST) {
            if (p->list_depth > 0) p->list_depth--;
            html__break(p, BRUCE_HTML_EVENT_PARAGRAPH_BREAK);
        } else if (p->current_tag == HTML_TAG_LIST_ITEM) {
            /* A LINE_BREAK, not the stronger PARAGRAPH_BREAK other block tags
             * close with -- browsers keep sibling <li>s snug against each
             * other (their default spacing comes from the enclosing
             * <ul>/<ol>'s own margin, not from each other), so a page with a
             * long list shouldn't read as a wall of separately-paragraphed
             * one-liners. */
            html__break(p, BRUCE_HTML_EVENT_LINE_BREAK);
        } else if (p->current_tag == HTML_TAG_BLOCK || html__is_landmark(p->current_tag, &landmark)) {
            html__break(p, BRUCE_HTML_EVENT_PARAGRAPH_BREAK);
        }
    }

    if (p->report_elements && (p->tag_is_closing || is_void)) {
        html__emit_element(p, BRUCE_HTML_EVENT_ELEMENT_END, false);
    }

    p->class_len = 0;
    p->class_value[0] = '\0';
    p->style_len = 0;
    p->style_value[0] = '\0';
    p->rel_value[0] = '\0';
    p->media_value[0] = '\0';
    p->hidden_attr = false;
    p->self_closing = false;
    p->has_href = false;
    p->has_src = false;
    p->has_alt = false;
    p->has_id = false;
    p->href_len = 0;
    p->src_len = 0;
    p->alt_len = 0;
    p->id_len = 0;
    return next;
}
