#include "browser_render.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "browser_layout.h"
#include "browser_store.h"
#include "core_sdk/config.h"
#include "core_sdk/display.h"
#include "core_sdk/memory.h"

#define BROWSER_CONTENT_MARGIN 2
#define BROWSER_CHROME_PADDING 5
#define BROWSER_WORD_BUF_MAX 64
/* Background blocks drawn per frame; more on screen at once are skipped. */
#define BROWSER_RENDER_BLOCKS_MAX 64
#define BROWSER_RENDER_BLOCK_RADIUS 3

typedef struct {
    bruce_display_color_t primary;
    bruce_display_color_t secondary;
    bruce_display_color_t background;
    bruce_display_color_t surface;
    bruce_display_color_t text;
    bruce_display_color_t text_muted;
    bruce_display_color_t border;
} browser_render__theme_t;

static void browser_render__get_theme(browser_render__theme_t *theme) {
    theme->primary = config__get_color_primary();
    theme->secondary = config__get_color_secondary();
    theme->background = config__get_color_background();
    theme->surface = config__get_color_surface();
    theme->text = config__get_color_text();
    theme->text_muted = config__get_color_text_muted();
    theme->border = config__get_color_border();
}

static void browser_render__metrics(int16_t *char_width, int16_t *char_height) {
    if (display__get_font_metrics(char_width, char_height) != BRUCE_OK || *char_width <= 0 || *char_height <= 0) {
        *char_width = 6;
        *char_height = 8;
    }
}

int browser_render__chrome_height(void) {
    int16_t char_width, char_height;
    browser_render__metrics(&char_width, &char_height);
    return char_height + 2 * BROWSER_CHROME_PADDING;
}

int browser_render__content_width(void) {
    int width = display__width() - 2 * BROWSER_CONTENT_MARGIN;
    return width > 0 ? width : 0;
}

int browser_render__view_height(void) {
    int height = display__height() - browser_render__chrome_height();
    return height > 0 ? height : 0;
}

static void browser_render__noop_visitor(const browser_layout_token_t *token, void *context) {
    (void)token;
    (void)context;
}

int browser_render__content_height(
    const browser_document_t *doc, float font_scale, browser_image_cache_t *image_cache
) {
    int16_t char_width, char_height;
    browser_render__metrics(&char_width, &char_height);
    return browser_layout__walk(
        doc, browser_render__content_width(), char_width, char_height, font_scale, image_cache,
        browser_render__noop_visitor, NULL
    );
}

int browser_render__max_scroll(const browser_document_t *doc, float font_scale, browser_image_cache_t *image_cache) {
    int max_scroll = browser_render__content_height(doc, font_scale, image_cache) - browser_render__view_height();
    return max_scroll > 0 ? max_scroll : 0;
}

typedef struct {
    size_t item_index;
    int y;
    bool found;
} browser_render__item_search_t;

static void browser_render__item_visitor(const browser_layout_token_t *token, void *context) {
    browser_render__item_search_t *search = context;
    if (token->block) return;
    if (!search->found && token->item_index >= search->item_index) {
        search->y = token->y;
        search->found = true;
    }
}

int browser_render__item_y(
    const browser_document_t *doc, size_t item_index, float font_scale, browser_image_cache_t *image_cache
) {
    int16_t char_width, char_height;
    browser_render__metrics(&char_width, &char_height);
    browser_render__item_search_t search = {.item_index = item_index};
    int height = browser_layout__walk(
        doc, browser_render__content_width(), char_width, char_height, font_scale, image_cache,
        browser_render__item_visitor, &search
    );
    return search.found ? search.y : height;
}

typedef struct {
    int after_y;
    int direction;
    bool done;
    bool found;
    browser_render_row_t row;
} browser_render__row_search_t;

static void browser_render__add_row_link(browser_render_row_t *row, int link_index) {
    if (link_index < 0) return;
    /* A multi-word link produces one token per word, all sharing the same
     * link_index -- only record it once per row. */
    if (row->link_count > 0 && row->link_indices[row->link_count - 1] == link_index) return;
    if (row->link_count >= BROWSER_ROW_MAX_LINKS) return;
    row->link_indices[row->link_count++] = link_index;
}

static void browser_render__row_visitor(const browser_layout_token_t *token, void *context) {
    browser_render__row_search_t *search = context;
    if (search->done || token->block) return;

    if (search->direction > 0) {
        if (token->y <= search->after_y) return;
        if (!search->found) {
            /* browser_layout__walk() visits tokens in non-decreasing y order,
             * so the first token clearing after_y already has the smallest
             * qualifying y -- it settles which row this is. */
            search->row = (browser_render_row_t){
                .y = token->y, .line_height = token->line_height, .link_count = 0, .image_index = -1
            };
            search->found = true;
        }
        if (token->y != search->row.y) {
            search->done = true; /* Moved past the target row; nothing further matters. */
            return;
        }
    } else {
        if (search->after_y >= 0 && token->y >= search->after_y) {
            search->done = true;
            return;
        }
        if (!search->found || token->y != search->row.y) {
            /* A later (walk order), still-qualifying row supersedes whatever
             * was the best candidate so far -- keep the last one standing. */
            search->row = (browser_render_row_t){
                .y = token->y, .line_height = token->line_height, .link_count = 0, .image_index = -1
            };
            search->found = true;
        }
    }

    if (token->line_height > search->row.line_height) search->row.line_height = token->line_height;
    browser_render__add_row_link(&search->row, token->link_index);
    if (token->image_index >= 0) search->row.image_index = token->image_index;
}

bool browser_render__find_row(
    const browser_document_t *doc, int after_y, int direction, float font_scale, browser_image_cache_t *image_cache,
    browser_render_row_t *out_row
) {
    if (out_row == NULL || direction == 0) return false;
    int16_t char_width, char_height;
    browser_render__metrics(&char_width, &char_height);
    browser_render__row_search_t search = {.after_y = after_y, .direction = direction, .done = false, .found = false};
    search.row.link_count = 0;
    browser_layout__walk(
        doc, browser_render__content_width(), char_width, char_height, font_scale, image_cache,
        browser_render__row_visitor, &search
    );
    if (!search.found) return false;
    *out_row = search.row;
    return true;
}

typedef struct {
    int x, y; /* Content-local point. */
    int link, image;
} browser_render__hit_t;

static void browser_render__hit_visitor(const browser_layout_token_t *token, void *context) {
    browser_render__hit_t *hit = context;
    if (token->block || hit->y < token->y || hit->y >= token->y + token->line_height) return;
    if (token->image_index >= 0) {
        hit->image = token->image_index;
        return;
    }
    if (token->link_index < 0) return;
    int16_t char_width, char_height;
    browser_render__metrics(&char_width, &char_height);
    /* A space's worth of slack each side, so a tap between two words of one link still counts. */
    int slack = (int)((float)char_width * token->scale);
    if (hit->x >= token->x - slack && hit->x < token->x + token->width + slack) hit->link = token->link_index;
}

void browser_render__hit(
    const browser_document_t *doc, const browser_view_state_t *view, browser_image_cache_t *image_cache, int x, int y,
    int *out_link, int *out_image
) {
    int16_t char_width, char_height;
    browser_render__metrics(&char_width, &char_height);
    browser_render__hit_t hit = {
        .x = x - BROWSER_CONTENT_MARGIN,
        .y = y - browser_render__chrome_height() + view->scroll_y,
        .link = -1,
        .image = -1,
    };
    browser_layout__walk(
        doc, browser_render__content_width(), char_width, char_height, view->font_scale, image_cache,
        browser_render__hit_visitor, &hit
    );
    *out_link = hit.link;
    *out_image = hit.link >= 0 ? -1 : hit.image;
}

int browser_render__chrome_hit(int x) {
    int16_t char_width, char_height;
    browser_render__metrics(&char_width, &char_height);
    int step = char_width + 4;
    /* Each arrow gets a full step plus padding; one glyph alone is too small to hit. */
    if (x < BROWSER_CONTENT_MARGIN + step + 2) return -1;
    if (x < BROWSER_CONTENT_MARGIN + 2 * step + 4) return 1;
    return 0;
}

typedef struct {
    const browser_document_t *doc;
    const browser_view_state_t *view;
    const browser_render__theme_t *theme;
    browser_image_cache_t *image_cache;
    int y_top;
    int view_height;
    unsigned card_count;
    const browser_link_t *next_logo;
} browser_render__draw_context_t;

static void browser_render__draw_placeholder(
    int x, int y, int w, int h, const char *text, bool selected, const browser_render__theme_t *theme
) {
    (void)display__fill_rect(x, y, w, h, theme->surface);
    (void)display__draw_rect(x, y, w, h, selected ? theme->primary : theme->border);
    (void)display__set_text_color(theme->text_muted);
    (void)display__set_text_size(1);

    int16_t char_width, char_height;
    browser_render__metrics(&char_width, &char_height);
    int text_w = browser_layout__text_columns(text, strlen(text)) * char_width;
    int text_x = x + (w - text_w) / 2;
    if (text_x < x + 2) text_x = x + 2; /* Longer than the box: pin to the left edge, not off it. */
    (void)display__draw_string(text, text_x, y + h / 2 - char_height / 2);
}

static void browser_render__draw_image_token(
    const browser_render__draw_context_t *ctx, const browser_layout_token_t *token, int screen_y
) {
    const browser_image_ref_t *image = &ctx->doc->images[token->image_index];
    int box_x = BROWSER_CONTENT_MARGIN, box_w = browser_render__content_width();
    bool selected = token->image_index == ctx->view->selected_image;

    /* Never fetches: images load only on an explicit Select press (see
     * browser_app.c's browser_app__fit_image()), so a page with several of
     * them scrolls at the same speed as one with none. */
    const image_bitmap_t *bitmap = NULL;
    bruce_result_t result = browser_image_cache__peek(ctx->image_cache, image->url, &bitmap);
    if (result == BRUCE_OK) {
        int draw_x = box_x + (box_w - bitmap->width) / 2;
        int draw_y = screen_y + (token->line_height - bitmap->height) / 2;
        result = display__draw_rgb_bitmap(
            (int16_t)draw_x, (int16_t)draw_y, bitmap->pixels, (int16_t)bitmap->width, (int16_t)bitmap->height
        );
        if (result == BRUCE_OK) {
            browser_image_cache__shown(ctx->image_cache, bitmap);
            if (selected) {
                (void)display__draw_rect(box_x, screen_y, box_w, token->line_height, ctx->theme->primary);
            }
            return;
        }
    }

    const char *alt = image->alt[0] != '\0' ? image->alt : "[image]";
    char text[BROWSER_ALT_MAX + 24];
    if (result == BRUCE_ERR_NOT_FOUND) {
        /* Not yet requested at all -- say so, or there's no way to tell it
         * apart from one that was tried and failed. */
        snprintf(text, sizeof(text), "%s - Select to load", alt);
    } else {
        snprintf(text, sizeof(text), "%s", alt);
    }
    browser_render__draw_placeholder(box_x, screen_y, box_w, token->line_height, text, selected, ctx->theme);
}

typedef struct {
    const char *cursor;
    int direction, x, y;
    browser_word_t found;
} browser_word_search_t;

static void browser_render__word_visitor(const browser_layout_token_t *token, void *context) {
    browser_word_search_t *search = context;
    if (!token->text_len || token->block) return;
    if (!search->direction) {
        if (search->y < token->y || search->y >= token->y + token->line_height ||
            search->x < token->x || search->x >= token->x + token->width + token->space_after) return;
    } else if (!search->cursor) {
        if (search->found.text || token->y + token->line_height <= search->y) return;
    } else if (search->direction > 0) {
        if (token->text <= search->cursor || search->found.text) return;
    } else if (token->text >= search->cursor) return;
    search->found = (browser_word_t){token->text, token->text_len, token->y, token->line_height};
}

browser_word_t browser_render__word(
    const browser_document_t *doc, const browser_view_state_t *view, browser_image_cache_t *cache,
    int direction, int x, int y
) {
    int16_t cw, ch;
    browser_render__metrics(&cw, &ch);
    browser_word_search_t search = {
        .cursor = view->cursor.text, .direction = direction, .x = x - BROWSER_CONTENT_MARGIN, .y = y
    };
    browser_layout__walk(doc, browser_render__content_width(), cw, ch, view->font_scale, cache,
                         browser_render__word_visitor, &search);
    return search.found;
}

static void browser_render__draw_text_token(
    const browser_render__draw_context_t *ctx, const browser_layout_token_t *token, int screen_y
) {
    /* Without the characters that draw nothing: the font would show a box for them. */
    char word[BROWSER_WORD_BUF_MAX];
    size_t len = 0;
    for (size_t i = 0; i < token->text_len && len < sizeof(word) - 4u;) {
        size_t skip = browser_layout__invisible_len(token->text + i, token->text_len - i);
        if (skip > 0) {
            i += skip;
            continue;
        }
        word[len++] = token->text[i++];
    }
    word[len] = '\0';

    float scale = token->scale;
    const browser_item_style_t *style = &ctx->doc->styles[token->style];
    bool selected = token->link_index >= 0 && token->link_index == ctx->view->selected_link;
    bruce_display_color_t fg = ctx->theme->text;
    if ((style->flags & BROWSER_STYLE_COLOR) != 0) fg = style->color;
    else if (token->heading_level > 0) fg = ctx->theme->secondary;
    else if (token->link_index >= 0) fg = ctx->theme->primary;

    if (ctx->view->cursor.text) {
        const char *cursor = ctx->view->cursor.text;
        const char *anchor = ctx->view->anchor.text ? ctx->view->anchor.text : cursor;
        selected = (token->text >= anchor && token->text <= cursor) ||
                   (token->text >= cursor && token->text <= anchor);
    }
    int x = BROWSER_CONTENT_MARGIN + token->x;
    int16_t char_width, char_height;
    browser_render__metrics(&char_width, &char_height);
    int text_height = (int)lroundf((float)char_height * scale);
    if (selected) {
        fg = ctx->theme->background;
        (void)display__fill_rect((int16_t)x, (int16_t)screen_y, (int16_t)token->width, (int16_t)text_height,
                                 ctx->theme->primary);
    } else if ((style->flags & BROWSER_STYLE_BACKGROUND) != 0) {
        /* An inline background, such as a button-like link: one run under the word and its space. */
        (void)display__fill_rect(
            (int16_t)(x - 1), (int16_t)(screen_y - 1), (int16_t)(token->width + token->space_after + 2),
            (int16_t)(text_height + 2), style->background
        );
    }
    (void)display__set_text_size(scale);
    (void)display__set_text_color(fg);
    (void)display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
    (void)display__draw_string(word, x, screen_y);
    /* The font has no bold face: draw it again one pixel right. */
    if ((style->flags & BROWSER_STYLE_BOLD) != 0) (void)display__draw_string(word, (int16_t)(x + 1), screen_y);
}

static void browser_render__draw_nav_header(
    const browser_render__draw_context_t *ctx, const browser_layout_token_t *token, int y
) {
    const browser_document_t *doc = ctx->doc;
    int x = BROWSER_CONTENT_MARGIN;
    int button_x = x + token->x;
    int h = token->line_height;
    bool selected = ctx->view->selected_link == token->link_index;
    (void)display__fill_rect(x, y, token->x + token->width, h, BRUCE_COLOR_BLACK);
    const image_bitmap_t *logo = NULL;
    if (doc->logo_image >= 0 &&
        browser_image_cache__peek(ctx->image_cache, doc->images[doc->logo_image].url, &logo) == BRUCE_OK &&
        logo->width <= token->x - 8 && logo->height <= h) {
        browser_image_cache__shown(ctx->image_cache, logo);
        (void)display__draw_rgb_bitmap(x + 4, y + (h - logo->height) / 2, logo->pixels, logo->width, logo->height);
    } else {
        int16_t cw, ch;
        browser_render__metrics(&cw, &ch);
        char title[BROWSER_TITLE_MAX];
        int chars = cw > 0 && token->x > 8 ? (token->x - 8) / cw : 0;
        snprintf(title, sizeof(title), "%.*s", chars, doc->title[0] ? doc->title : doc->url);
        (void)display__set_text_size(1);
        (void)display__set_text_color(BRUCE_COLOR_WHITE);
        (void)display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
        (void)display__draw_string(title, x + 4, y + (h - ch) / 2);
    }
    if (selected) (void)display__fill_rect(button_x, y, token->width, h, ctx->theme->primary);
    for (int dy = -6; dy <= 6; dy += 6) {
        (void)display__fill_rect(button_x + (token->width - 18) / 2, y + h / 2 + dy - 1, 18, 2,
                                 selected ? ctx->theme->background : BRUCE_COLOR_WHITE);
    }
}

static void browser_render__card_line(
    const char *text, size_t len, int x, int y, int columns, float scale, bruce_display_color_t color
) {
    if (columns <= 0) return;
    char line[128];
    size_t n = 0;
    while (n < len && columns > 0) {
        size_t end = n + 1;
        while (end < len && ((unsigned char)text[end] & 0xc0) == 0x80) ++end;
        if (end >= sizeof(line) || (columns == 1 && end < len)) {
            if (n >= 2 && (unsigned char)line[n - 1] < 128 && (unsigned char)line[n - 2] < 128) {
                line[n - 2] = line[n - 1] = '.';
            }
            line[n++] = '.';
            break;
        }
        memcpy(line + n, text + n, end - n);
        n = end;
        --columns;
    }
    line[n] = 0;
    (void)display__set_text_size(scale);
    (void)display__set_text_color(color);
    (void)display__draw_string(line, x, y);
}

static void browser_render__card(browser_render__draw_context_t *ctx, const browser_layout_token_t *t, int y) {
    const browser_link_t *link = &ctx->doc->links[t->link_index];
    const browser_render__theme_t *theme = ctx->theme;
    int x = BROWSER_CONTENT_MARGIN, w = t->width, h = t->line_height - 4;
    y += 2;
    bool selected = ctx->view->selected_link == t->link_index;
    if (ctx->view->cursor.text) {
        const char *cursor = ctx->view->cursor.text;
        const char *anchor = ctx->view->anchor.text ? ctx->view->anchor.text : cursor;
        selected = (t->text >= anchor && t->text <= cursor) || (t->text >= cursor && t->text <= anchor);
    }
    (void)display__fill_round_rect(x, y, w, h, 6, theme->surface);
    (void)display__draw_round_rect(x, y, w, h, 6, selected ? theme->primary : theme->border);
    (void)display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
    int16_t cw, ch;
    browser_render__metrics(&cw, &ch);
    const int size = BROWSER_STORE_ICON_SIZE;
    int left = x + 6, top = y + (h - size) / 2;
    if (w >= size + 8 * cw) {
        const image_bitmap_t *icon = NULL;
        char url[BROWSER_URL_MAX];
        /* Never cancel another card's request or cycle more URLs than the cache can hold. */
        if (ctx->card_count++ < BROWSER_IMAGE_CACHE_SLOTS && browser_store__logo_url(link->info.slug, url)) {
            if (browser_image_cache__peek(ctx->image_cache, url, &icon) == BRUCE_ERR_NOT_FOUND &&
                !ctx->next_logo) ctx->next_logo = link;
        }
        if (icon) {
            (void)display__draw_rgb_bitmap(left + (size - icon->width) / 2, top + (size - icon->height) / 2,
                                           icon->pixels, icon->width, icon->height);
        } else {
            (void)display__fill_round_rect(left, top, size, size, 5, theme->background);
            size_t first = 1;
            while (first < t->text_len && ((unsigned char)t->text[first] & 0xc0) == 0x80) ++first;
            browser_render__card_line(t->text, first, left + size / 2 - cw, top + size / 2 - ch, 1, 2, theme->primary);
        }
        left += size + 8;
    }
    int width = x + w - left - 6;
    int title_h = (int)ceilf(ch * t->scale);
    int row = y + (h - title_h - 2 * ch - 8) / 2;
    browser_render__card_line(t->text, t->text_len, left, row, width / ceilf(cw * t->scale),
                              t->scale, selected ? theme->primary : theme->text);
    const char *meta = link->info.message;
    size_t len = strcspn(meta, "\n");
    row += title_h + 4;
    browser_render__card_line(meta, len, left, row, width / cw, 1, theme->secondary);
    const char *desc = meta + len + strspn(meta + len, "\n");
    browser_render__card_line(desc, strcspn(desc, "\r\n"), left, row + ch + 4, width / cw, 1, theme->text_muted);
}

static void browser_render__token_visitor(const browser_layout_token_t *token, void *context) {
    browser_render__draw_context_t *ctx = context;
    if (token->block) return;
    int screen_y = ctx->y_top + (token->y - ctx->view->scroll_y);
    if (screen_y + token->line_height <= ctx->y_top || screen_y >= ctx->y_top + ctx->view_height) return;

    if (ctx->doc->items[token->item_index].kind == BROWSER_ITEM_NAV_HEADER)
        browser_render__draw_nav_header(ctx, token, screen_y);
    else if (token->image_index >= 0) browser_render__draw_image_token(ctx, token, screen_y);
    else if (token->link_index >= 0 && ctx->doc->links[token->link_index].is_info)
        browser_render__card(ctx, token, screen_y);
    else if (token->text_len > 0) browser_render__draw_text_token(ctx, token, screen_y);
}

/* Marks the top bar part Up/Down selected: filled in the primary color, its text on it in the background's. */
static void browser_render__chrome_mark(int x, int width, const browser_render__theme_t *theme) {
    (void)display__fill_rect((int16_t)x, 0, (int16_t)width, (int16_t)browser_render__chrome_height(), theme->primary);
    (void)display__set_text_color(theme->background);
}

static void browser_render__draw_chrome(
    const browser_document_t *doc, const browser_history_t *history, int progress,
    const browser_render__theme_t *theme, int focus
) {
    int width = display__width();
    int height = browser_render__chrome_height();
    (void)display__fill_rect(0, 0, width, height, theme->surface);
    if (progress >= 0) {
        if (progress > 100) progress = 100;
        int progress_width = width * progress / 100;
        if (progress_width > 0)
            (void)display__fill_rect(0, 0, progress_width, height, theme->primary);
    }

    int16_t char_width, char_height;
    browser_render__metrics(&char_width, &char_height);
    int text_y = BROWSER_CHROME_PADDING;

    (void)display__set_text_size(1);
    (void)display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
    int step = char_width + 4;
    (void)display__set_text_color(
        browser_history__can_go_back(history) ? theme->text : theme->text_muted
    );
    if (focus == BROWSER_CHROME_BACK) browser_render__chrome_mark(BROWSER_CONTENT_MARGIN - 2, step, theme);
    (void)display__draw_string("<", BROWSER_CONTENT_MARGIN, text_y);
    (void)display__set_text_color(
        browser_history__can_go_forward(history) ? theme->text : theme->text_muted
    );
    if (focus == BROWSER_CHROME_FORWARD) browser_render__chrome_mark(BROWSER_CONTENT_MARGIN + step - 2, step, theme);
    (void)display__draw_string(">", BROWSER_CONTENT_MARGIN + step, text_y);

    int url_x = BROWSER_CONTENT_MARGIN + 2 * step;
    int max_chars = (width - url_x - BROWSER_CONTENT_MARGIN) / char_width;
    if (max_chars < 0) max_chars = 0;
    /* A plain memcpy, not snprintf("%s", ...), because GCC's
     * -Werror=format-truncation can't see that `cap` (runtime-computed from
     * the display width) already bounds doc->url's copy into `shown` --  it
     * only sees doc->url's static array size (BROWSER_URL_MAX) against
     * sizeof(shown) and flags the deliberate truncation as an error. */
    char shown[96];
    size_t cap = (size_t)max_chars < sizeof(shown) - 1u ? (size_t)max_chars : sizeof(shown) - 1u;
    size_t url_len = strlen(doc->url);
    size_t copy_len = url_len < cap ? url_len : cap;
    memcpy(shown, doc->url, copy_len);
    shown[copy_len] = '\0';
    (void)display__set_text_color(theme->text);
    if (focus == BROWSER_CHROME_URL) browser_render__chrome_mark(url_x - 2, width - url_x + 2, theme);
    (void)display__draw_string(shown, url_x, text_y);
}

typedef struct {
    int16_t x, y, width, height; /* On screen. */
    uint16_t color;
    uint8_t depth;
    bool square;
} browser_render__block_t;

typedef struct {
    int y_top, view_height, scroll_y;
    browser_render__block_t blocks[BROWSER_RENDER_BLOCKS_MAX];
    size_t count;
    const browser_document_t *doc;
} browser_render__block_list_t;

static void browser_render__block_visitor(const browser_layout_token_t *token, void *context) {
    browser_render__block_list_t *list = context;
    if (!token->block || list->count >= BROWSER_RENDER_BLOCKS_MAX) return;
    int screen_y = list->y_top + token->y - list->scroll_y;
    if (screen_y + token->line_height <= list->y_top || screen_y >= list->y_top + list->view_height) return;
    /* Keep it on the screen's coordinates: a tall block may start far above it. */
    int top = screen_y > list->y_top - 8 ? screen_y : list->y_top - 8;
    int bottom = screen_y + token->line_height;
    int limit = list->y_top + list->view_height + 8;
    if (bottom > limit) bottom = limit;
    list->blocks[list->count++] = (browser_render__block_t){
        .x = (int16_t)(BROWSER_CONTENT_MARGIN + token->x),
        .y = (int16_t)top,
        .width = (int16_t)token->width,
        .height = (int16_t)(bottom - top),
        .color = list->doc->styles[token->style].background,
        .depth = token->block_depth,
        .square = token->square,
    };
}

/* Fills the backgrounds of the blocks on screen, outer ones first. Blocks are
 * reported when they end, so inner ones come first and are sorted here. */
static void browser_render__draw_blocks(
    const browser_document_t *doc, const browser_view_state_t *view, browser_image_cache_t *image_cache,
    int char_width, int char_height
) {
    browser_render__block_list_t *list = memory__malloc(sizeof(*list));
    if (list == NULL) return;
    list->y_top = browser_render__chrome_height();
    list->view_height = browser_render__view_height();
    list->scroll_y = view->scroll_y;
    list->count = 0;
    list->doc = doc;
    browser_layout__walk(
        doc, browser_render__content_width(), char_width, char_height, view->font_scale, image_cache,
        browser_render__block_visitor, list
    );
    for (size_t i = 1; i < list->count; ++i) {
        browser_render__block_t block = list->blocks[i];
        size_t j = i;
        while (j > 0 && list->blocks[j - 1].depth > block.depth) {
            list->blocks[j] = list->blocks[j - 1];
            j--;
        }
        list->blocks[j] = block;
    }
    for (size_t i = 0; i < list->count; ++i) {
        const browser_render__block_t *block = &list->blocks[i];
        if (block->square) {
            (void)display__fill_rect(block->x, block->y, block->width, block->height, block->color);
        } else {
            (void)display__fill_round_rect(
                block->x, block->y, block->width, block->height, BROWSER_RENDER_BLOCK_RADIUS, block->color
            );
        }
    }
    memory__free(list);
}

bruce_result_t browser_render__draw(
    const browser_document_t *doc, const browser_view_state_t *view, const browser_history_t *history,
    browser_image_cache_t *image_cache
) {
    bruce_result_t result = display__begin_frame();
    if (result != BRUCE_OK) return result;
    browser_render__theme_t theme;
    browser_render__get_theme(&theme);
    (void)display__fill_screen(doc->has_page_background ? doc->page_background : theme.background);

    int16_t char_width, char_height;
    browser_render__metrics(&char_width, &char_height);
    browser_render__draw_context_t ctx = {
        .doc = doc,
        .view = view,
        .theme = &theme,
        .image_cache = image_cache,
        .y_top = browser_render__chrome_height(),
        .view_height = browser_render__view_height(),
    };
    browser_image_cache__begin_frame(image_cache);
    if (ctx.view_height > 0) {
        if (doc->block_count > 0) browser_render__draw_blocks(doc, view, image_cache, char_width, char_height);
        browser_layout__walk(
            doc, browser_render__content_width(), char_width, char_height, view->font_scale, image_cache,
            browser_render__token_visitor, &ctx
        );
    }

    /* Drawn last, on top of the content: token_visitor only skips a row once
     * it's entirely outside the viewport, so a row straddling y_top (its
     * scroll position landing mid-row rather than exactly on a row
     * boundary -- e.g. after a page-scroll press) still draws in full, and
     * without this the part of it above y_top would bleed over the chrome
     * bar instead of being covered by it. */
    if (view->cursor.text) {
        (void)display__fill_rect(0, 0, display__width(), ctx.y_top, theme.surface);
        (void)display__set_text_size(1);
        (void)display__set_text_color(theme.text);
        (void)display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
        (void)display__draw_string(view->anchor.text ? "Cancel | Last word: copy" : "Cancel | First word",
                                   BROWSER_CONTENT_MARGIN, BROWSER_CHROME_PADDING);
    } else {
        browser_render__draw_chrome(doc, history, -1, &theme, view->chrome_focus);
    }

    result = display__present();
    if (ctx.next_logo && !browser_image_cache__loading(image_cache)) {
        char url[BROWSER_URL_MAX];
        const image_bitmap_t *icon;
        if (browser_store__logo_url(ctx.next_logo->info.slug, url))
            browser_image_cache__get(image_cache, url, BROWSER_STORE_ICON_SIZE, BROWSER_STORE_ICON_SIZE,
                                     theme.surface, &icon);
    }
    return result;
}

bruce_result_t browser_render__draw_loading(
    const browser_document_t *doc, const browser_history_t *history, int progress, const char *message
) {
    bruce_result_t result = display__begin_frame();
    if (result != BRUCE_OK) return result;
    browser_render__theme_t theme;
    browser_render__get_theme(&theme);
    (void)display__fill_screen(theme.background);
    browser_render__draw_chrome(doc, history, progress < 0 ? 0 : progress, &theme, BROWSER_CHROME_NONE);
    if (message != NULL) {
        int16_t char_width, char_height;
        browser_render__metrics(&char_width, &char_height);
        int y = browser_render__chrome_height() + browser_render__view_height() / 2 - char_height;
        (void)display__set_text_color(theme.text);
        (void)display__draw_centre_string(message, display__width() / 2, y);
        (void)display__set_text_color(theme.text_muted);
        (void)display__draw_centre_string("Back to stop", display__width() / 2, y + char_height + 4);
    }
    return display__present();
}

size_t browser_render__store_popup(const browser_link_t *link, browser_image_cache_t *cache,
                                   bool download, size_t offset) {
    browser_render__theme_t theme;
    browser_render__get_theme(&theme);
    int w = display__width(), h = display__height(), actions = h - BROWSER_STORE_ACTION_HEIGHT;
    int16_t cw, ch;
    browser_render__metrics(&cw, &ch);
    if (display__begin_frame() != BRUCE_OK) return 0;
    display__fill_screen(theme.background);
    display__fill_round_rect(3, 3, w - 6, h - 6, 8, theme.surface);
    display__draw_round_rect(3, 3, w - 6, h - 6, 8, theme.border);
    display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
    const image_bitmap_t *icon = NULL;
    char url[BROWSER_URL_MAX];
    if (browser_store__logo_url(link->info.slug, url)) browser_image_cache__peek(cache, url, &icon);
    int left = 11;
    if (icon && w >= 180) {
        display__draw_rgb_bitmap(left + (48 - icon->width) / 2, 8 + (48 - icon->height) / 2,
                                 icon->pixels, icon->width, icon->height);
        left += 56;
    }
    const char *title = link->info.title, *meta = link->info.message;
    size_t len = strcspn(meta, "\n");
    int width = w - left - 10;
    float scale = strlen(title) * 2 * cw <= (size_t)width ? 2 : 1.5f;
    browser_render__card_line(title, strlen(title), left, 12, width / ceilf(cw * scale), scale, theme.text);
    browser_render__card_line(meta, len, left, 36, width / cw, 1, theme.secondary);
    display__draw_line(11, 59, w - 12, 59, theme.border);

    const char *desc = meta + len + strspn(meta + len, "\n");
    const char *p = desc + offset;
    int cols = (w - 24) / cw;
    for (int y = 64; *p && y + ch <= actions - 2 && cols > 0; y += ch + 2) {
        size_t n = strcspn(p, "\r\n");
        if (n > (size_t)cols) {
            n = cols;
            while (n && ((unsigned char)p[n] & 0xc0) == 0x80) --n;
            size_t word = n;
            while (word && p[word] != ' ') --word;
            if (word) n = word;
        }
        if (!n && *p != '\n' && *p != '\r') break;
        browser_render__card_line(p, n, 12, y, cols, 1, theme.text_muted);
        p += n;
        p += strspn(p, " \r\n");
    }
    size_t next = *p && p > desc + offset ? (size_t)(p - desc) : 0;
    if (next || offset) {
        display__set_text_color(theme.primary);
        display__set_text_size(1);
        display__draw_right_string(next ? "More >" : "Top ^", w - 12, 48);
    }
    for (int i = 0; i < 2; ++i) {
        int x = i ? w / 2 + 2 : 9, bw = w / 2 - 11;
        bool active = i == (int)download;
        bruce_display_color_t ink = active ? theme.background : theme.text;
        if (active) display__fill_round_rect(x, actions, bw, 24, 5, theme.primary);
        else display__draw_round_rect(x, actions, bw, 24, 5, theme.border);
        display__set_text_size(1);
        display__set_text_color(ink);
        int center = x + bw / 2, cy = actions + 12;
        bool arrow = i && bw >= 8 * cw + 20;
        if (arrow) {
            int ax = center - 4 * cw - 7;
            display__draw_line(ax, cy - 6, ax, cy + 2, ink);
            display__draw_line(ax - 3, cy - 1, ax, cy + 2, ink);
            display__draw_line(ax + 3, cy - 1, ax, cy + 2, ink);
            display__draw_line(ax - 4, cy + 5, ax + 4, cy + 5, ink);
        }
        display__draw_centre_string(i ? "Download" : "Cancel", center + (arrow ? 7 : 0), cy - ch / 2);
    }
    display__present();
    return next;
}
