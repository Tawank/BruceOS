#pragma once

/**
 * @brief HTML parser.
 *
 * This is intentionally not a DOM: ESP32 RAM is too tight to hold a parsed
 * tree of an arbitrary web page. Instead the parser is a byte-at-a-time SAX
 * style tokenizer -- feed it bytes as they arrive over HTTP (see
 * `bruce_http_response_chunk_cb_t` in core_sdk/http.h) and it reports a
 * small vocabulary of content events as it recognizes them: plain text
 * runs, link/heading boundaries, image references, line/paragraph breaks,
 * and main/article/nav/footer landmark starts. `script,
 * `style`, and markup the vocabulary below doesn't describe are silently
 * skipped rather than reported.
 *
 * Any module that wants "the readable content of an HTML page" -- a
 * browser, a feed reader, a page-title lookup -- can reuse this instead of
 * writing its own tag stripper.
 *
 * Text is whitespace-collapsed (a run of spaces/tabs/newlines becomes one
 * space) and HTML entities are decoded. `href`/`src` attribute values are
 * resolved to absolute URLs against the parser's base URL before being
 * reported.
 *
 * Not permission-gated.
 */

#include <stdbool.h>
#include <stddef.h>

#include "core_sdk/result.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BRUCE_HTML_EVENT_TITLE,          /* `text` is the decoded <title> content. */
    BRUCE_HTML_EVENT_TEXT,           /* `text` is a whitespace-collapsed text run. */
    BRUCE_HTML_EVENT_LINK_START,     /* `text` is the link's resolved absolute URL. */
    BRUCE_HTML_EVENT_LINK_END,
    BRUCE_HTML_EVENT_IMAGE,          /* `text` is the image's resolved absolute URL;
                                       * `alt` is its optional alt text. */
    BRUCE_HTML_EVENT_ANCHOR,         /* `text` is an element's decoded `id` attribute. */
    BRUCE_HTML_EVENT_HEADING_START,  /* `value` is the heading level, 1-6. */
    BRUCE_HTML_EVENT_HEADING_END,
    BRUCE_HTML_EVENT_LINE_BREAK,     /* <br>, or an <li> closing (kept snug against its siblings). */
    BRUCE_HTML_EVENT_PARAGRAPH_BREAK,/* End of a block element such as <p>, <div>, or a <ul>/<ol>. */
    BRUCE_HTML_EVENT_LANDMARK_START, /* <main>/<article>/<nav>/<footer> open; `value` is a bruce_html_landmark_t. */
    BRUCE_HTML_EVENT_LIST_ITEM_START,/* <li> open; `value` is its <ul>/<ol> nesting depth (1 = not nested). */
    /* The events below come only after html__parser_report_elements(). */
    BRUCE_HTML_EVENT_ELEMENT_START,  /* Any start tag. `text` is the lowercase tag name, `class_name`
                                       * and `style` its class and style attributes, `alt` its id and
                                       * `media` its media attribute (each may be empty). `value` is 1
                                       * for an element with no end tag
                                       * (<img>, <br>, "<x/>"): its ELEMENT_END follows straight away.
                                       * Comes before the tag's other events. */
    BRUCE_HTML_EVENT_ELEMENT_END,    /* Any end tag, matched or not. `text` is the lowercase tag name. Comes
                                       * after the tag's other events. */
    BRUCE_HTML_EVENT_STYLE_TEXT,     /* A piece of a <style> element's CSS; the pieces arrive in order. */
    BRUCE_HTML_EVENT_STYLESHEET,     /* <link rel="stylesheet">: `text` is the resolved URL, `media`
                                       * its media attribute (may be empty). */
} bruce_html_event_type_t;

/* Named regions a reader may want to jump straight to, reported by
 * BRUCE_HTML_EVENT_LANDMARK_START's `value`. */
typedef enum {
    BRUCE_HTML_LANDMARK_MAIN,
    BRUCE_HTML_LANDMARK_ARTICLE,
    BRUCE_HTML_LANDMARK_NAV,
    BRUCE_HTML_LANDMARK_FOOTER,
} bruce_html_landmark_t;

typedef struct {
    bruce_html_event_type_t type;
    /* Borrowed pointers, valid only for the duration of the callback. Never
     * NUL-terminated by contract; always use the paired _len. */
    const char *text;
    size_t text_len;
    const char *alt;
    size_t alt_len;
    int value;
    /* BRUCE_HTML_EVENT_ELEMENT_START only; empty otherwise. */
    const char *class_name;
    size_t class_name_len;
    const char *style;
    size_t style_len;
    /* BRUCE_HTML_EVENT_ELEMENT_START and BRUCE_HTML_EVENT_STYLESHEET; empty otherwise. */
    const char *media;
    size_t media_len;
    /* BRUCE_HTML_EVENT_ELEMENT_START: the element has the hidden attribute. */
    bool hidden;
} bruce_html_event_t;

/* Called synchronously as the parser recognizes each event. `text`/`alt`
 * pointers are only valid for the duration of the call; copy anything that
 * must outlive it. */
typedef void (*bruce_html_event_cb_t)(const bruce_html_event_t *event, void *context);

typedef struct bruce_html_parser bruce_html_parser_t;

/**
 * @brief Creates a streaming parser.
 *
 * `base_url` is used to resolve relative `href`/`src` attributes and is
 * copied; it may be NULL if the caller only wants text/structure events
 * (relative links/images are then reported unresolved, exactly as written
 * in the markup).
 *
 * @param base_url URL used to resolve relative href/src attributes, or NULL.
 * @param callback Called synchronously as each event is recognized.
 * @param context Opaque pointer passed back to callback.
 * @param out_parser Receives the new parser.
 */
bruce_result_t html__parser_create(
    const char *base_url, bruce_html_event_cb_t callback, void *context, bruce_html_parser_t **out_parser
);

/**
 * @brief Feeds the next chunk of HTML bytes.
 *
 * May be called repeatedly with partial data (e.g. directly from an HTTP
 * response chunk callback); the parser carries incomplete tags/entities
 * across calls.
 *
 * @param parser Parser to feed.
 * @param data HTML bytes to parse.
 * @param len Number of bytes in data.
 */
bruce_result_t html__parser_feed(bruce_html_parser_t *parser, const void *data, size_t len);

/**
 * @brief Turns element and style events on or off.
 *
 * Off by default. On, the parser also reports every start and end tag, the
 * text of <style> elements and <link rel="stylesheet"> URLs (see
 * BRUCE_HTML_EVENT_ELEMENT_START and the events after it), so a caller can
 * apply CSS. Long attribute values are cut to 400 bytes.
 *
 * @param parser Parser to change.
 * @param enable True to report the events.
 */
void html__parser_report_elements(bruce_html_parser_t *parser, bool enable);

/**
 * @brief Feeds HTML bytes, stopping early if the callback calls html__parser_pause().
 *
 * Works like html__parser_feed(), but when the event callback calls
 * html__parser_pause() the parser stops right after the byte that caused
 * that event. Feed the remaining bytes (from `data + *out_used`) later, for
 * example once a stylesheet has been fetched.
 *
 * @param parser Parser to feed.
 * @param data HTML bytes to parse.
 * @param len Number of bytes in data.
 * @param out_used Receives how many bytes were parsed; less than len only when paused.
 */
bruce_result_t
html__parser_feed_partial(bruce_html_parser_t *parser, const void *data, size_t len, size_t *out_used);

/**
 * @brief Asks html__parser_feed_partial() to stop after the current event.
 *
 * Call it from the event callback. html__parser_feed() ignores it.
 *
 * @param parser The parser whose callback is running.
 */
void html__parser_pause(bruce_html_parser_t *parser);

/**
 * @brief Flushes any pending text run and closes out open elements.
 *
 * Call once after the last html__parser_feed().
 *
 * @param parser Parser to finish.
 */
bruce_result_t html__parser_finish(bruce_html_parser_t *parser);

/**
 * @brief Destroys a parser created by html__parser_create().
 *
 * @param parser Parser to destroy.
 */
void html__parser_destroy(bruce_html_parser_t *parser);

/**
 * @brief Resolves `ref` against `base_url` into an absolute URL written to `out_url`.
 *
 * (absolute, scheme-relative, absolute-path, or relative). Returns false if
 * the result would not fit `out_capacity` or `ref`/`base_url` is malformed.
 * `ref` is returned unchanged (copied) when it is already absolute.
 *
 * @param base_url Base URL to resolve against.
 * @param ref URL reference to resolve (absolute, scheme-relative, absolute-path, or relative).
 * @param out_url Buffer to receive the resolved absolute URL.
 * @param out_capacity Size of out_url in bytes.
 */
bool html__resolve_url(const char *base_url, const char *ref, char *out_url, size_t out_capacity);

#ifdef __cplusplus
}
#endif
