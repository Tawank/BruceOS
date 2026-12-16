#include "browser_layout.h"

#include <math.h>

#include "browser_store.h"

#include "core_sdk/memory.h"

#define BROWSER_LAYOUT_LINE_GAP 2
#define BROWSER_LAYOUT_PARAGRAPH_GAP 6
/* Room above and below the content of a block with a background. */
#define BROWSER_LAYOUT_BLOCK_PAD 3
/* Left and right inset of a block's content, for the first few levels of nesting. */
#define BROWSER_LAYOUT_BLOCK_INSET 4
#define BROWSER_LAYOUT_BLOCK_INSET_LEVELS 3
#define BROWSER_LAYOUT_BLOCK_DEPTH_MAX 16
/* Words held back until their row is complete, so the row can be centered or
 * right-aligned. A row with more words is drawn in parts, left-aligned. */
#define BROWSER_LAYOUT_ROW_MAX 32
/* Table columns; more cells in a row join the last column. */
#define BROWSER_LAYOUT_TABLE_COLS 16
/* Room left and right of a table cell's text, which shrinks to 1 before
 * words are split; and above and below it. */
#define BROWSER_LAYOUT_CELL_PAD_X 4
#define BROWSER_LAYOUT_CELL_PAD_Y 2
/* Smallest text size a table shrinks to before it splits words instead. */
#define BROWSER_LAYOUT_TABLE_MIN_SCALE 1.0f

size_t browser_layout__invisible_len(const char *text, size_t len) {
    if (len < 3) return 0;
    const uint8_t *p = (const uint8_t *)text;
    if (p[0] == 0xEF && p[1] == 0xB8 && (p[2] == 0x8E || p[2] == 0x8F)) return 3; /* U+FE0E, U+FE0F */
    if (p[0] == 0xE2 && p[1] == 0x80 && (p[2] == 0x8B || p[2] == 0x8D)) return 3; /* U+200B, U+200D */
    return 0;
}

int browser_layout__text_columns(const char *text, size_t len) {
    int columns = 0;
    size_t i = 0;
    while (i < len) {
        size_t skip = browser_layout__invisible_len(text + i, len - i);
        if (skip > 0) {
            i += skip;
            continue;
        }
        if (((uint8_t)text[i] & 0xC0u) != 0x80u) columns++;
        i++;
    }
    return columns;
}

/* Bytes of `text` that make up its first `columns` characters, at least one. */
static size_t browser_layout__prefix_bytes(const char *text, size_t len, int columns) {
    if (columns < 1) columns = 1;
    int seen = 0;
    size_t i = 0;
    while (i < len) {
        size_t skip = browser_layout__invisible_len(text + i, len - i);
        if (skip > 0) {
            i += skip;
            continue;
        }
        if (((uint8_t)text[i] & 0xC0u) != 0x80u) {
            if (seen == columns) return i;
            seen++;
        }
        i++;
    }
    return len;
}

float browser_layout__heading_scale(int heading_level, float font_scale_delta) {
    float base;
    switch (heading_level) {
    case 1: base = 4.0f; break;
    case 2: base = 3.0f; break;
    case 3: base = 3.0f; break;
    default: base = 2.0f; break;
    }
    float scale = base + font_scale_delta;
    if (scale < 0.5f) scale = 0.5f;
    if (scale > 8.0f) scale = 8.0f; /* display__set_text_size() clamps at 8 too; keep it off the wall here as well. */
    return scale;
}

float browser_layout__item_scale(const browser_document_t *doc, const browser_item_t *item, float font_scale_delta) {
    const browser_item_style_t *style = &doc->styles[item->style];
    if (style->scale_half == 0) return browser_layout__heading_scale(item->heading_level, font_scale_delta);
    float scale = (float)style->scale_half / 2.0f + font_scale_delta;
    if (scale < 0.5f) scale = 0.5f;
    if (scale > 8.0f) scale = 8.0f;
    return scale;
}

typedef struct {
    int y;
    int inset;
    uint8_t style;
} browser_layout_block_t;

typedef struct {
    const browser_document_t *doc;
    int width;
    browser_layout_visitor_t visitor;
    void *context;
    int x, y;
    /* Tallest line_height of any token placed on the current row so far (0 =
     * nothing placed yet this row). A row isn't always one item -- e.g. a
     * heading item is immediately followed by plain-text item with no break
     * between them (HEADING_END emits none) -- so the row's real height can
     * exceed the line_h of whichever item happens to trigger the wrap off of
     * it. Advancing y by just that item's own line_h would make the next row
     * overlap the taller one. */
    int row_height;
    int inset; /* Left and right margin from the blocks we are inside. */
    browser_layout_token_t row[BROWSER_LAYOUT_ROW_MAX];
    size_t row_count;
    browser_layout_block_t blocks[BROWSER_LAYOUT_BLOCK_DEPTH_MAX];
    size_t block_depth;
    /* The table being laid out: x and width of each column, padding included. */
    int column_x[BROWSER_LAYOUT_TABLE_COLS];
    int column_width[BROWSER_LAYOUT_TABLE_COLS];
    int cell_pad;      /* Left and right of the text in each cell. */
    bool left_aligned; /* Cell text ignores its alignment: a stacked table. */
} browser_layout_walk_t;

static int browser_layout__avail(const browser_layout_walk_t *walk) { return walk->width - 2 * walk->inset; }

/* Hands the held words of the current row to the visitor, shifted for the
 * row's alignment (taken from its first word). */
static void browser_layout__flush_tokens(browser_layout_walk_t *walk) {
    if (walk->row_count == 0) return;
    const browser_layout_token_t *last = &walk->row[walk->row_count - 1];
    int row_width = last->x + last->width;
    uint8_t flags = walk->doc->styles[walk->row[0].style].flags;
    int offset = 0;
    if ((flags & BROWSER_STYLE_CENTER) != 0) offset = (browser_layout__avail(walk) - row_width) / 2;
    else if ((flags & BROWSER_STYLE_RIGHT) != 0) offset = browser_layout__avail(walk) - row_width;
    if (offset < 0) offset = 0;
    walk->row[walk->row_count - 1].space_after = 0;
    for (size_t i = 0; i < walk->row_count; ++i) {
        walk->row[i].x += walk->inset + offset;
        walk->visitor(&walk->row[i], walk->context);
    }
    walk->row_count = 0;
}

/* Ends the current row and moves down by its height, or `empty_height` when nothing is on it. */
static void browser_layout__end_row(browser_layout_walk_t *walk, int empty_height) {
    browser_layout__flush_tokens(walk);
    walk->y += walk->row_height > 0 ? walk->row_height : empty_height;
    walk->x = 0;
    walk->row_height = 0;
}

static void browser_layout__add_token(browser_layout_walk_t *walk, const browser_layout_token_t *token) {
    if (walk->row_count >= BROWSER_LAYOUT_ROW_MAX) browser_layout__flush_tokens(walk);
    walk->row[walk->row_count++] = *token;
}

static void browser_layout__text(browser_layout_walk_t *walk, size_t index, int char_width, int char_height, float delta) {
    const browser_item_t *item = &walk->doc->items[index];
    float scale = browser_layout__item_scale(walk->doc, item, delta);
    int line_h = (int)lroundf((float)char_height * scale) + BROWSER_LAYOUT_LINE_GAP;
    int space_px = (int)lroundf((float)char_width * scale);
    const char *text = walk->doc->text_pool + item->text_offset;
    size_t len = item->text_len;
    size_t k = 0;
    while (k < len) {
        int avail = browser_layout__avail(walk);
        if (text[k] == ' ') {
            if (walk->x > 0) {
                if (walk->x + space_px <= avail) {
                    walk->x += space_px;
                    if (walk->row_count > 0 && walk->row[walk->row_count - 1].item_index == index) {
                        walk->row[walk->row_count - 1].space_after = space_px;
                    }
                } else {
                    browser_layout__end_row(walk, line_h);
                }
            }
            k++;
            continue;
        }
        size_t start = k;
        while (k < len && text[k] != ' ') k++;
        size_t word_len = k - start;
        int word_px = (int)lroundf((float)browser_layout__text_columns(text + start, word_len) * (float)char_width * scale);
        if (walk->x > 0 && walk->x + word_px > avail) browser_layout__end_row(walk, line_h);
        browser_layout_token_t token = {
            .item_index = index,
            .x = walk->x,
            .y = walk->y,
            .line_height = line_h,
            .width = word_px,
            .scale = scale,
            .text = text + start,
            .text_len = word_len,
            .heading_level = item->heading_level,
            .link_index = item->link_index,
            .image_index = -1,
            .style = item->style,
        };
        browser_layout__add_token(walk, &token);
        if (line_h > walk->row_height) walk->row_height = line_h;
        walk->x += word_px;
        /* An overlong single word (no spaces to wrap on, e.g. a bare URL) is
         * drawn once where it lands and may overflow this one line; the next
         * token still starts fresh. */
        if (walk->x > avail) browser_layout__end_row(walk, line_h);
    }
}

static void browser_layout__close_block(browser_layout_walk_t *walk, size_t index, int base_line_height) {
    if (walk->x > 0 || walk->row_count > 0) browser_layout__end_row(walk, base_line_height);
    browser_layout_block_t *block = &walk->blocks[--walk->block_depth];
    walk->y += BROWSER_LAYOUT_BLOCK_PAD;
    browser_layout_token_t token = {
        .item_index = index,
        .x = block->inset,
        .y = block->y,
        .line_height = walk->y - block->y,
        .width = walk->width - 2 * block->inset,
        .link_index = -1,
        .image_index = -1,
        .style = block->style,
        .block = true,
        .block_depth = (uint8_t)walk->block_depth,
    };
    walk->inset = block->inset;
    walk->visitor(&token, walk->context);
}

/* ---- Tables ------------------------------------------------------------------------ */

static bool browser_layout__is_break(uint8_t kind) {
    return kind == BROWSER_ITEM_LINE_BREAK || kind == BROWSER_ITEM_PARAGRAPH_BREAK;
}

/* The item after the last one of the cell or row whose content starts at `i`. */
static size_t browser_layout__part_end(const browser_document_t *doc, size_t i, size_t end, bool row) {
    for (; i < end; ++i) {
        uint8_t kind = doc->items[i].kind;
        if (kind == BROWSER_ITEM_TABLE_ROW || (!row && kind == BROWSER_ITEM_TABLE_CELL)) break;
    }
    return i;
}

/* Characters of the longest piece of a word, split after its hyphens as browsers do. */
static int browser_layout__longest_piece(const char *word, size_t len) {
    int longest = 0;
    size_t start = 0;
    for (size_t i = 0; i < len; ++i) {
        if (word[i] != '-' && i + 1 < len) continue;
        int piece = browser_layout__text_columns(word + start, i + 1 - start);
        if (piece > longest) longest = piece;
        start = i + 1;
    }
    return longest;
}

/* Bytes of the longest start of `word` that fits in `columns` characters:
 * up to a hyphen if one fits, else cut anywhere. At least one character. */
static size_t browser_layout__fitting_piece(const char *word, size_t len, int columns) {
    size_t hyphen = 0;
    for (size_t i = 0; i + 1 < len; ++i) {
        if (word[i] != '-') continue;
        if (browser_layout__text_columns(word, i + 1) > columns) break;
        hyphen = i + 1;
    }
    return hyphen > 0 ? hyphen : browser_layout__prefix_bytes(word, len, columns);
}

/* The longest word piece and the longest line of a cell's items [i, end), in characters. */
static void browser_layout__measure_cell(const browser_document_t *doc, size_t i, size_t end, int *min, int *max) {
    int line = 0;
    bool space = false;
    for (; i < end; ++i) {
        const browser_item_t *item = &doc->items[i];
        if (browser_layout__is_break(item->kind)) {
            line = 0;
            space = false;
            continue;
        }
        if (item->kind != BROWSER_ITEM_TEXT) continue;
        const char *text = doc->text_pool + item->text_offset;
        size_t k = 0;
        while (k < item->text_len) {
            if (text[k] == ' ') {
                space = line > 0;
                k++;
                continue;
            }
            size_t start = k;
            while (k < item->text_len && text[k] != ' ') k++;
            int word = browser_layout__text_columns(text + start, k - start);
            if (word == 0) continue;
            int piece = browser_layout__longest_piece(text + start, k - start);
            if (piece > *min) *min = piece;
            line += (space ? 1 : 0) + word;
            space = false;
            if (line > *max) *max = line;
        }
    }
}

/* Hands a held line of cell text to the visitor, aligned in a cell of `width`
 * at (x0, y0); or drops it when only measuring. */
static void browser_layout__flush_cell_line(browser_layout_walk_t *walk, int x0, int y0, int width, bool emit) {
    if (walk->row_count == 0) return;
    const browser_layout_token_t *last = &walk->row[walk->row_count - 1];
    int line_width = last->x + last->width;
    uint8_t flags = walk->left_aligned ? 0 : walk->doc->styles[walk->row[0].style].flags;
    int offset = 0;
    if ((flags & BROWSER_STYLE_CENTER) != 0) offset = (width - line_width) / 2;
    else if ((flags & BROWSER_STYLE_RIGHT) != 0) offset = width - line_width;
    if (offset < 0) offset = 0;
    walk->row[walk->row_count - 1].space_after = 0;
    for (size_t i = 0; emit && i < walk->row_count; ++i) {
        walk->row[i].x += x0 + offset;
        walk->row[i].y += y0;
        walk->visitor(&walk->row[i], walk->context);
    }
    walk->row_count = 0;
}

typedef struct {
    float scale;
    int char_px; /* One character at `scale`. */
    int line_height;
} browser_layout_table_text_t;

/* Lays out a cell's items [i, end) in `width` px at (x0, y0), splitting words
 * too long for it. Returns the height of its text. Only measures unless `emit`. */
static int browser_layout__cell(
    browser_layout_walk_t *walk, size_t i, size_t end, int x0, int y0, int width,
    const browser_layout_table_text_t *t, bool emit
) {
    const browser_document_t *doc = walk->doc;
    int x = 0, y = 0;
    bool space = false;
    walk->row_count = 0;
    for (; i < end; ++i) {
        const browser_item_t *item = &doc->items[i];
        if (browser_layout__is_break(item->kind)) {
            if (x > 0) {
                browser_layout__flush_cell_line(walk, x0, y0, width, emit);
                y += t->line_height;
                x = 0;
            }
            space = false;
            continue;
        }
        if (item->kind != BROWSER_ITEM_TEXT) continue;
        const char *text = doc->text_pool + item->text_offset;
        size_t k = 0;
        while (k < item->text_len) {
            if (text[k] == ' ') {
                space = x > 0;
                k++;
                continue;
            }
            size_t start = k;
            while (k < item->text_len && text[k] != ' ') k++;
            const char *word = text + start;
            size_t word_len = k - start;
            while (word_len > 0) {
                int columns = browser_layout__text_columns(word, word_len);
                if (columns == 0) break;
                int space_px = space ? t->char_px : 0;
                if (x > 0 && x + space_px + columns * t->char_px > width) {
                    browser_layout__flush_cell_line(walk, x0, y0, width, emit);
                    y += t->line_height;
                    x = 0;
                    space_px = 0;
                }
                size_t take = word_len;
                if (x + space_px + columns * t->char_px > width) {
                    /* Longer than the whole cell: split it. */
                    take = browser_layout__fitting_piece(word, word_len, (width - x - space_px) / t->char_px);
                    columns = browser_layout__text_columns(word, take);
                }
                if (walk->row_count >= BROWSER_LAYOUT_ROW_MAX) browser_layout__flush_cell_line(walk, x0, y0, width, emit);
                if (space_px > 0 && walk->row_count > 0) walk->row[walk->row_count - 1].space_after = space_px;
                x += space_px;
                walk->row[walk->row_count++] = (browser_layout_token_t){
                    .item_index = i,
                    .x = x,
                    .y = y,
                    .line_height = t->line_height,
                    .width = columns * t->char_px,
                    .scale = t->scale,
                    .text = word,
                    .text_len = take,
                    .heading_level = item->heading_level,
                    .link_index = item->link_index,
                    .image_index = -1,
                    .style = item->style,
                };
                x += columns * t->char_px;
                space = false;
                word += take;
                word_len -= take;
                if (word_len > 0) {
                    browser_layout__flush_cell_line(walk, x0, y0, width, emit);
                    y += t->line_height;
                    x = 0;
                }
            }
        }
    }
    if (walk->row_count > 0 || x > 0) {
        browser_layout__flush_cell_line(walk, x0, y0, width, emit);
        y += t->line_height;
    }
    return y;
}

static void browser_layout__table_block(
    browser_layout_walk_t *walk, size_t index, int x, int y, int width, int height, uint8_t style, size_t depth,
    bool square
) {
    if ((walk->doc->styles[style].flags & BROWSER_STYLE_BACKGROUND) == 0) return;
    browser_layout_token_t token = {
        .item_index = index,
        .x = x,
        .y = y,
        .line_height = height,
        .width = width,
        .link_index = -1,
        .image_index = -1,
        .style = style,
        .block = true,
        .block_depth = (uint8_t)(depth < 255 ? depth : 255),
        .square = square,
    };
    walk->visitor(&token, walk->context);
}

static void browser_layout__table_text(browser_layout_table_text_t *t, float scale, int char_width, int char_height) {
    t->scale = scale;
    t->char_px = (int)lroundf((float)char_width * scale);
    if (t->char_px < 1) t->char_px = 1;
    t->line_height = (int)lroundf((float)char_height * scale) + BROWSER_LAYOUT_LINE_GAP;
}

/* The cell item of column `column` in the row [row, row_end) and the end of
 * that cell; false when the row has fewer cells. */
static bool browser_layout__nth_cell(
    const browser_document_t *doc, size_t row, size_t row_end, size_t column, size_t *out_cell, size_t *out_end
) {
    size_t c = 0;
    for (size_t j = row + 1; j < row_end;) {
        if (doc->items[j].kind != BROWSER_ITEM_TABLE_CELL) {
            j++;
            continue;
        }
        size_t cell_end = browser_layout__part_end(doc, j + 1, row_end, false);
        if (c++ == column) {
            *out_cell = j;
            *out_end = cell_end;
            return true;
        }
        j = cell_end;
    }
    return false;
}

/* The number of cells in the row [row, row_end), and whether all are header cells. */
static size_t browser_layout__row_cells(const browser_document_t *doc, size_t row, size_t row_end, bool *out_header) {
    size_t count = 0;
    bool header = true;
    for (size_t j = row + 1; j < row_end; ++j) {
        if (doc->items[j].kind != BROWSER_ITEM_TABLE_CELL) continue;
        count++;
        if ((doc->styles[doc->items[j].style].flags & BROWSER_STYLE_HEADER) == 0) header = false;
    }
    *out_header = header && count > 0;
    return count;
}

/* The longest word piece and line of each column of the rows [first_row, end), in characters. */
static size_t browser_layout__measure_columns(
    const browser_document_t *doc, size_t first_row, size_t end, int *min_chars, int *max_chars
) {
    size_t columns = 0;
    for (size_t r = first_row; r < end;) {
        size_t row_end = browser_layout__part_end(doc, r + 1, end, true);
        size_t cell, cell_end;
        size_t c = 0;
        for (; c < BROWSER_LAYOUT_TABLE_COLS && browser_layout__nth_cell(doc, r, row_end, c, &cell, &cell_end); ++c) {
            browser_layout__measure_cell(doc, cell + 1, cell_end, &min_chars[c], &max_chars[c]);
        }
        if (c > columns) columns = c;
        r = row_end;
    }
    for (size_t c = 0; c < columns; ++c) {
        if (min_chars[c] < 1) min_chars[c] = 1;
        if (max_chars[c] < 1) max_chars[c] = 1;
    }
    return columns;
}

/* Picks the text size, cell padding and column widths for a grid of
 * `columns`: the largest size, down to BROWSER_LAYOUT_TABLE_MIN_SCALE, at
 * which no word has to be split. False when even that doesn't fit. */
static bool browser_layout__fit_grid(
    browser_layout_walk_t *walk, size_t columns, const int *min_chars, const int *max_chars, int char_width,
    int char_height, float delta, browser_layout_table_text_t *t
) {
    int avail = browser_layout__avail(walk);
    float body = browser_layout__heading_scale(0, delta);
    float min_scale = body < BROWSER_LAYOUT_TABLE_MIN_SCALE ? body : BROWSER_LAYOUT_TABLE_MIN_SCALE;
    int min_total = 0, max_total = 0;
    for (size_t c = 0; c < columns; ++c) {
        min_total += min_chars[c];
        max_total += max_chars[c];
    }
    float scale = body;
    int pad = 2 * BROWSER_LAYOUT_CELL_PAD_X;
    while (scale - 0.5f >= min_scale &&
           (int)lroundf((float)min_total * (float)char_width * scale) + (int)columns * pad > avail) {
        scale -= 0.5f;
    }
    while (pad > 2 && (int)lroundf((float)min_total * (float)char_width * scale) + (int)columns * pad > avail) {
        pad -= 2;
    }
    browser_layout__table_text(t, scale, char_width, char_height);
    int content = avail - (int)columns * pad;
    int min_px = min_total * t->char_px, max_px = max_total * t->char_px;
    if (min_px > content && columns > 1) return false;
    if (min_px > content) {
        /* A word too long for the screen gets split at any size: keep the normal one. */
        browser_layout__table_text(t, body, char_width, char_height);
        min_px = min_total * t->char_px;
        max_px = max_total * t->char_px;
    }

    /* Every column gets room for its longest word, and the rest is shared out
     * by how much more its longest line wants -- or, when space is tight,
     * evenly, to keep the columns apart. */
    walk->cell_pad = pad / 2;
    int x = 0;
    for (size_t c = 0; c < columns; ++c) {
        int lo = min_chars[c] * t->char_px, hi = max_chars[c] * t->char_px;
        int width = lo;
        if (max_px <= content) width = hi;
        else if (min_px > content) width = content; /* One column: its long words get split. */
        else if (pad < 2 * BROWSER_LAYOUT_CELL_PAD_X) width = lo + (content - min_px) / (int)columns;
        else width = lo + (int)((int64_t)(hi - lo) * (content - min_px) / (max_px - min_px));
        walk->column_x[c] = x;
        walk->column_width[c] = width + pad;
        x += width + pad;
    }
    return true;
}

/* Lays out the rows [first_row, end) as a grid of the columns fit_grid() picked. */
static void browser_layout__grid(
    browser_layout_walk_t *walk, size_t first_row, size_t end, size_t columns, const browser_layout_table_text_t *t,
    size_t depth, int table_width
) {
    const browser_document_t *doc = walk->doc;
    for (size_t r = first_row; r < end;) {
        size_t row_end = browser_layout__part_end(doc, r + 1, end, true);
        int heights[BROWSER_LAYOUT_TABLE_COLS] = {0};
        int content_height = 0;
        size_t cell, cell_end, c = 0;
        for (; c < columns && browser_layout__nth_cell(doc, r, row_end, c, &cell, &cell_end); ++c) {
            int width = walk->column_width[c] - 2 * walk->cell_pad;
            heights[c] = browser_layout__cell(walk, cell + 1, cell_end, 0, 0, width, t, false);
            if (heights[c] > content_height) content_height = heights[c];
        }
        if (c > 0) {
            if (content_height == 0) content_height = t->line_height;
            int row_height = content_height + 2 * BROWSER_LAYOUT_CELL_PAD_Y;
            for (size_t k = 0; k < c && browser_layout__nth_cell(doc, r, row_end, k, &cell, &cell_end); ++k) {
                int x = walk->inset + walk->column_x[k];
                int width = walk->column_width[k] - 2 * walk->cell_pad;
                /* Cells are centered vertically, as browsers do by default. */
                int y = walk->y + BROWSER_LAYOUT_CELL_PAD_Y + (content_height - heights[k]) / 2;
                browser_layout__cell(walk, cell + 1, cell_end, x + walk->cell_pad, y, width, t, true);
                browser_layout__table_block(
                    walk, cell, x, walk->y, walk->column_width[k], row_height, doc->items[cell].style, depth + 2, true
                );
            }
            browser_layout__table_block(
                walk, r, walk->inset, walk->y, table_width, row_height, doc->items[r].style, depth + 1, true
            );
            walk->y += row_height;
        }
        r = row_end;
    }
}

/* Lays out the rows [first_row, end) for a screen too narrow for their
 * columns, as responsive pages do: each row becomes a card with one line per
 * cell, labeled with the header row's cell of that column if there is one. */
static void browser_layout__stacked(
    browser_layout_walk_t *walk, size_t first_row, size_t end, size_t columns, const int *min_chars, int char_width,
    int char_height, float delta, size_t depth
) {
    const browser_document_t *doc = walk->doc;
    size_t labels_end = browser_layout__part_end(doc, first_row + 1, end, true);
    bool header;
    (void)browser_layout__row_cells(doc, first_row, labels_end, &header);
    int label_min = 0, label_max = 0, value_min = 1;
    size_t cell, cell_end;
    for (size_t c = 0; header && c < columns && browser_layout__nth_cell(doc, first_row, labels_end, c, &cell, &cell_end);
         ++c) {
        browser_layout__measure_cell(doc, cell + 1, cell_end, &label_min, &label_max);
    }
    for (size_t c = 0; c < columns; ++c) {
        if (min_chars[c] > value_min) value_min = min_chars[c];
    }

    int avail = browser_layout__avail(walk);
    int pad = BROWSER_LAYOUT_CELL_PAD_X;
    int pads = (header ? 4 : 2) * pad;
    float body = browser_layout__heading_scale(0, delta);
    float min_scale = body < BROWSER_LAYOUT_TABLE_MIN_SCALE ? body : BROWSER_LAYOUT_TABLE_MIN_SCALE;
    float scale = body;
    while (scale - 0.5f >= min_scale &&
           (int)lroundf((float)(label_min + value_min) * (float)char_width * scale) + pads > avail) {
        scale -= 0.5f;
    }
    if ((int)lroundf((float)(label_min + value_min) * (float)char_width * scale) + pads > avail) {
        scale = body; /* Words get split at any size: keep the normal one. */
    }
    browser_layout_table_text_t t;
    browser_layout__table_text(&t, scale, char_width, char_height);
    /* The labels take what they need, up to 2/5 of the width. */
    int label_width = 0;
    if (header) {
        int most = (avail - pads) * 2 / 5;
        label_width = label_max * t.char_px;
        if (label_width > most) label_width = most;
        if (label_width < label_min * t.char_px) label_width = label_min * t.char_px;
    }
    int label_box = header ? label_width + 2 * pad : 0;
    int value_width = avail - label_box - 2 * pad;
    if (value_width < t.char_px) value_width = t.char_px;

    walk->left_aligned = true;
    for (size_t r = header ? labels_end : first_row; r < end;) {
        size_t row_end = browser_layout__part_end(doc, r + 1, end, true);
        int row_y = walk->y;
        walk->y += BROWSER_LAYOUT_CELL_PAD_Y;
        for (size_t c = 0; c < columns && browser_layout__nth_cell(doc, r, row_end, c, &cell, &cell_end); ++c) {
            size_t label = 0, label_end = 0;
            bool labeled = header && browser_layout__nth_cell(doc, first_row, labels_end, c, &label, &label_end);
            int height = browser_layout__cell(walk, cell + 1, cell_end, 0, 0, value_width, &t, false);
            if (labeled) {
                int label_height = browser_layout__cell(walk, label + 1, label_end, 0, 0, label_width, &t, false);
                if (label_height > height) height = label_height;
                browser_layout__cell(walk, label + 1, label_end, walk->inset + pad, walk->y, label_width, &t, true);
            }
            if (height == 0) continue; /* Neither has anything to show. */
            browser_layout__cell(walk, cell + 1, cell_end, walk->inset + label_box + pad, walk->y, value_width, &t, true);
            browser_layout__table_block(
                walk, cell, walk->inset + label_box, walk->y - 1, value_width + 2 * pad, height + 2,
                doc->items[cell].style, depth + 2, true
            );
            walk->y += height;
        }
        walk->y += BROWSER_LAYOUT_CELL_PAD_Y;
        browser_layout__table_block(
            walk, r, walk->inset, row_y, avail, walk->y - row_y, doc->items[r].style, depth + 1, true
        );
        r = row_end;
    }
    walk->left_aligned = false;
}

/* Lays out the table that starts at item `start`; returns the index of its end item. */
static size_t browser_layout__table(
    browser_layout_walk_t *walk, size_t start, int char_width, int char_height, float delta, int base_line_height
) {
    const browser_document_t *doc = walk->doc;
    size_t end = start + 1;
    while (end < doc->item_count && doc->items[end].kind != BROWSER_ITEM_TABLE_END) end++;

    /* What comes before the first row, such as a <caption>, flows as usual. */
    size_t first_row = start + 1;
    for (; first_row < end && doc->items[first_row].kind != BROWSER_ITEM_TABLE_ROW; ++first_row) {
        uint8_t kind = doc->items[first_row].kind;
        if (kind == BROWSER_ITEM_TEXT) browser_layout__text(walk, first_row, char_width, char_height, delta);
        else if (browser_layout__is_break(kind)) browser_layout__end_row(walk, base_line_height);
    }
    if (walk->x > 0 || walk->row_count > 0) browser_layout__end_row(walk, base_line_height);

    int min_chars[BROWSER_LAYOUT_TABLE_COLS] = {0}, max_chars[BROWSER_LAYOUT_TABLE_COLS] = {0};
    size_t columns = browser_layout__measure_columns(doc, first_row, end, min_chars, max_chars);
    if (columns == 0) return end;
    int table_y = walk->y;
    size_t depth = walk->block_depth;
    int table_width = browser_layout__avail(walk);
    browser_layout_table_text_t t;
    if (browser_layout__fit_grid(walk, columns, min_chars, max_chars, char_width, char_height, delta, &t)) {
        table_width = walk->column_x[columns - 1] + walk->column_width[columns - 1];
        browser_layout__grid(walk, first_row, end, columns, &t, depth, table_width);
    } else {
        browser_layout__stacked(walk, first_row, end, columns, min_chars, char_width, char_height, delta, depth);
    }
    browser_layout__table_block(
        walk, start, walk->inset, table_y, table_width, walk->y - table_y, doc->items[start].style, depth, false
    );
    return end;
}

int browser_layout__walk(
    const browser_document_t *doc, int width, int char_width, int char_height, float font_scale_delta,
    browser_image_cache_t *image_cache, browser_layout_visitor_t visitor, void *context
) {
    if (doc == NULL || visitor == NULL || width <= 0 || char_width <= 0 || char_height <= 0) return 0;

    /* Holds a row of tokens: too big for some task stacks, so it's not a local. */
    browser_layout_walk_t *walk = memory__malloc(sizeof(*walk));
    if (walk == NULL) return 0;
    *walk = (browser_layout_walk_t){.doc = doc, .width = width, .visitor = visitor, .context = context};
    int base_line_height =
        (int)lroundf((float)char_height * browser_layout__heading_scale(0, font_scale_delta)) +
        BROWSER_LAYOUT_LINE_GAP;

    for (size_t i = 0; i < doc->item_count; ++i) {
        const browser_item_t *item = &doc->items[i];
        if (item->nav_group && doc->menu_link >= 0) continue;
        switch (item->kind) {
        case BROWSER_ITEM_TEXT: {
            if (item->link_index < 0 || !doc->links[item->link_index].is_info) {
                browser_layout__text(walk, i, char_width, char_height, font_scale_delta);
                break;
            }
            if (walk->x || walk->row_count) browser_layout__end_row(walk, base_line_height);
            float scale = browser_layout__item_scale(doc, item, font_scale_delta);
            int height = (int)ceilf(char_height * scale) + 2 * char_height + 8;
            if (height < BROWSER_STORE_ICON_SIZE) height = BROWSER_STORE_ICON_SIZE;
            browser_layout_token_t card = {
                .item_index = i, .y = walk->y, .width = width, .line_height = height + 16,
                .text = doc->text_pool + item->text_offset, .text_len = item->text_len,
                .scale = scale, .link_index = item->link_index, .image_index = -1,
            };
            visitor(&card, context);
            walk->y += card.line_height;
            break;
        }
        case BROWSER_ITEM_NAV_HEADER: {
            if (walk->x || walk->row_count) browser_layout__end_row(walk, base_line_height);
            int button = width < BROWSER_NAV_BUTTON_WIDTH ? width : BROWSER_NAV_BUTTON_WIDTH;
            browser_layout_token_t token = {
                .item_index = i, .x = width - button, .y = walk->y, .width = button,
                .line_height = BROWSER_NAV_HEIGHT, .link_index = item->link_index, .image_index = -1
            };
            visitor(&token, context);
            walk->y += BROWSER_NAV_HEIGHT;
            break;
        }
        case BROWSER_ITEM_IMAGE: {
            if (walk->x != 0 || walk->row_count > 0) browser_layout__end_row(walk, base_line_height);
            /* Once loaded, size the row to the image's real fitted height
             * (see browser_app__fit_image()) instead of the placeholder --
             * a square/vertical image fit up to the full viewport height
             * needs far more than BROWSER_IMAGE_BOX_HEIGHT to avoid the next
             * row overlapping it. */
            int box_height = BROWSER_IMAGE_BOX_HEIGHT;
            const image_bitmap_t *bitmap = NULL;
            if (image_cache != NULL &&
                browser_image_cache__peek(image_cache, doc->images[item->image_index].url, &bitmap) == BRUCE_OK &&
                bitmap->height > 0) {
                box_height = bitmap->height;
            }
            browser_layout_token_t token = {
                .item_index = i,
                .x = 0,
                .y = walk->y,
                .line_height = box_height,
                .width = width,
                .link_index = -1,
                .image_index = item->image_index,
                .style = item->style,
            };
            visitor(&token, context);
            walk->y += box_height;
            walk->x = 0;
            walk->row_height = 0;
            break;
        }
        case BROWSER_ITEM_LINE_BREAK: browser_layout__end_row(walk, base_line_height); break;
        case BROWSER_ITEM_PARAGRAPH_BREAK:
            browser_layout__end_row(walk, base_line_height);
            walk->y += BROWSER_LAYOUT_PARAGRAPH_GAP;
            break;
        case BROWSER_ITEM_BLOCK_START:
            if (walk->x > 0 || walk->row_count > 0) browser_layout__end_row(walk, base_line_height);
            if (walk->block_depth >= BROWSER_LAYOUT_BLOCK_DEPTH_MAX) break;
            walk->blocks[walk->block_depth++] = (browser_layout_block_t){
                .y = walk->y, .inset = walk->inset, .style = item->style
            };
            walk->y += BROWSER_LAYOUT_BLOCK_PAD;
            if (walk->block_depth <= BROWSER_LAYOUT_BLOCK_INSET_LEVELS) walk->inset += BROWSER_LAYOUT_BLOCK_INSET;
            break;
        case BROWSER_ITEM_BLOCK_END:
            if (walk->block_depth > 0) browser_layout__close_block(walk, i, base_line_height);
            break;
        case BROWSER_ITEM_TABLE_START:
            if (walk->x > 0 || walk->row_count > 0) browser_layout__end_row(walk, base_line_height);
            i = browser_layout__table(walk, i, char_width, char_height, font_scale_delta, base_line_height);
            break;
        default: break;
        }
    }
    /* The document ended mid-line (no trailing break/close event flushed
     * it) -- account for that last open row using its real tracked height,
     * or a page ending on e.g. a heading with no closing tag would report a
     * content height shorter than what actually gets drawn. */
    if (walk->x > 0 || walk->row_count > 0) browser_layout__end_row(walk, base_line_height);
    while (walk->block_depth > 0) browser_layout__close_block(walk, doc->item_count, base_line_height);
    int height = walk->y;
    memory__free(walk);
    return height;
}
