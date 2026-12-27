#include "page_jpeg.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jerror.h"
#include "jpeglib.h"

#include "core_sdk/image.h"
#include "core_sdk/memory.h"
#include "core_sdk/runtime.h"
#include "core_sdk/storage.h"

enum { PAGE_LONG_EDGE = 1400, PAGE_JPEG_CAPACITY = 768 * 1024 };

typedef struct {
    struct jpeg_compress_struct jpeg;
    struct jpeg_error_mgr error;
    struct jpeg_destination_mgr destination;
    jmp_buf recovery;
    bruce_result_t result;
} page_jpeg_t;

static void page_jpeg__error(j_common_ptr jpeg) {
    page_jpeg_t *page = jpeg->client_data;
    page->result = jpeg->err->msg_code == JERR_OUT_OF_MEMORY ? BRUCE_ERR_NO_MEMORY :
                   jpeg->err->msg_code == JERR_BUFFER_SIZE ? BRUCE_ERR_RESOURCE_LIMIT : BRUCE_ERR_IO;
    longjmp(page->recovery, 1);
}

static void page_jpeg__destination_noop(j_compress_ptr jpeg) {
    (void)jpeg;
}

static boolean page_jpeg__destination_full(j_compress_ptr jpeg) {
    ERREXIT(jpeg, JERR_BUFFER_SIZE);
    return FALSE;
}

static double page_jpeg__paper_ratio(const char *media) {
    const char *dimensions = strrchr(media, '_');
    if (!dimensions) return 210.0 / 297.0;
    char *end;
    double width = strtod(dimensions + 1, &end);
    if (*end != 'x' || !(width > 0)) return 210.0 / 297.0;
    double height = strtod(end + 1, &end);
    if (!(height > 0) || (strcmp(end, "mm") && strcmp(end, "in"))) return 210.0 / 297.0;
    double ratio = width / height;
    return ratio >= 0.25 && ratio <= 4.0 ? ratio : 210.0 / 297.0;
}

void printers__page_dimensions(const char *media, unsigned *width, unsigned *height) {
    double ratio = page_jpeg__paper_ratio(media);
    *width = ratio < 1 ? (unsigned)(PAGE_LONG_EDGE * ratio) : PAGE_LONG_EDGE;
    *height = ratio > 1 ? (unsigned)(PAGE_LONG_EDGE / ratio) : PAGE_LONG_EDGE;
}

void printers__page_image_size(unsigned page_width, unsigned page_height, unsigned source_width,
                               unsigned source_height, unsigned scale, unsigned *width, unsigned *height) {
    // Match the five percent margin on each side of the printed page.
    unsigned image_width = page_width * 9 * scale / 1000;
    unsigned image_height = page_height * 9 * scale / 1000;
    if (image_width * source_height > image_height * source_width) {
        image_width = image_height * source_width / source_height;
    } else {
        image_height = image_width * source_height / source_width;
    }
    *width = image_width ? image_width : 1;
    *height = image_height ? image_height : 1;
}

typedef bruce_result_t (*page_jpeg__gray_row_t)(void *context, unsigned y, JSAMPROW *row);

static bruce_result_t page_jpeg__encode(const image_bitmap_t *bitmap,
                                       page_jpeg__gray_row_t gray_row, void *context,
                                       unsigned width, unsigned height, unsigned scale,
                                       void *data, size_t *out_size) {
    page_jpeg_t *page = memory__calloc(1, sizeof(*page));
    JSAMPLE *row = gray_row ? NULL : memory__malloc(width * 3);
    if (!page || (!gray_row && !row)) {
        memory__free(row);
        memory__free(page);
        return BRUCE_ERR_NO_MEMORY;
    }

    page->jpeg.err = jpeg_std_error(&page->error);
    page->error.error_exit = page_jpeg__error;
    page->jpeg.client_data = page;
    if (setjmp(page->recovery) != 0) goto cleanup;

    jpeg_create_compress(&page->jpeg);
    page->destination.init_destination = page_jpeg__destination_noop;
    page->destination.empty_output_buffer = page_jpeg__destination_full;
    page->destination.term_destination = page_jpeg__destination_noop;
    page->destination.next_output_byte = data;
    page->destination.free_in_buffer = PAGE_JPEG_CAPACITY;
    page->jpeg.dest = &page->destination;
    page->jpeg.image_width = width;
    page->jpeg.image_height = height;
    page->jpeg.input_components = gray_row ? 1 : 3;
    page->jpeg.in_color_space = gray_row ? JCS_GRAYSCALE : JCS_RGB;
    jpeg_set_defaults(&page->jpeg);
    jpeg_set_quality(&page->jpeg, 85, TRUE);

    unsigned image_width = 0, image_height = 0;
    if (bitmap) {
        printers__page_image_size(width, height, bitmap->width, bitmap->height, scale, &image_width, &image_height);
    }
    unsigned left = (width - image_width) / 2;
    unsigned top = (height - image_height) / 2;

    jpeg_start_compress(&page->jpeg, TRUE);
    while (page->jpeg.next_scanline < height) {
        unsigned y = page->jpeg.next_scanline;
        if (y % 32 == 0) {
            page->result = runtime__delay(1);
            if (page->result != BRUCE_OK) goto cleanup;
        }
        if (gray_row) {
            JSAMPROW scanline;
            page->result = gray_row(context, y, &scanline);
            if (page->result != BRUCE_OK) goto cleanup;
            jpeg_write_scanlines(&page->jpeg, &scanline, 1);
            continue;
        }
        memset(row, 255, width * 3);
        if (y >= top && y < top + image_height) {
            unsigned source_y = (y - top) * bitmap->height / image_height;
            const uint16_t *pixels = bitmap->pixels + (size_t)source_y * bitmap->width;
            JSAMPLE *dst = row + left * 3;
            for (unsigned x = 0; x < image_width; ++x) {
                uint16_t color = pixels[x * bitmap->width / image_width];
                unsigned red = color >> 11;
                unsigned green = (color >> 5) & 63;
                unsigned blue = color & 31;
                *dst++ = (red << 3) | (red >> 2);
                *dst++ = (green << 2) | (green >> 4);
                *dst++ = (blue << 3) | (blue >> 2);
            }
        }
        JSAMPROW scanline = row;
        jpeg_write_scanlines(&page->jpeg, &scanline, 1);
    }
    jpeg_finish_compress(&page->jpeg);
    *out_size = PAGE_JPEG_CAPACITY - page->destination.free_in_buffer;
    page->result = BRUCE_OK;

cleanup:
    jpeg_destroy_compress(&page->jpeg);
    bruce_result_t result = page->result;
    memory__free(row);
    memory__free(page);
    return result;
}

bruce_result_t printers__page_jpeg(const char *path, const char *media, unsigned scale,
                                  const void **out_data, size_t *out_size) {
    if (scale < 1 || scale > 100) return BRUCE_ERR_INVALID_ARGUMENT;
    const bruce_image_draw_options_t options = {.background = BRUCE_COLOR_WHITE};
    image_bitmap_t bitmap = {0};
    bruce_result_t result = image__get_bitmap_from_file(path, &options, &bitmap);
    if (result != BRUCE_OK) return result;

    void *data = (void *)memory__external_malloc_writable(PAGE_JPEG_CAPACITY);
    if (!data) {
        image__bitmap_release(&bitmap);
        return BRUCE_ERR_NO_MEMORY;
    }
    unsigned width, height;
    printers__page_dimensions(media, &width, &height);
    result = page_jpeg__encode(&bitmap, NULL, NULL, width, height, scale, data, out_size);
    image__bitmap_release(&bitmap);
    if (result == BRUCE_OK) *out_data = data;
    else memory__external_free(data);
    return result;
}

enum { TEXT_CELL_WIDTH = 6, TEXT_LINE_HEIGHT = 12 };

typedef struct {
    bruce_file_id_t file;
    uint8_t bytes[1024];
    size_t position;
    size_t count;
    uint32_t word[PAGE_LONG_EDGE / TEXT_CELL_WIDTH];
    unsigned word_count;
    unsigned word_index;
    bruce_result_t result;
} page_text_reader_t;

static int page_text__byte(page_text_reader_t *reader) {
    if (reader->position == reader->count) {
        reader->result = storage__read(reader->file, reader->bytes, sizeof(reader->bytes), &reader->count);
        reader->position = 0;
        if (reader->result != BRUCE_OK || !reader->count) return -1;
    }
    return reader->bytes[reader->position++];
}

static int page_text__next(page_text_reader_t *reader) {
    int first = page_text__byte(reader);
    if (first < 0 || first < 0x80) {
        if (first != '\r') return first;
        int next = page_text__byte(reader);
        if (next >= 0 && next != '\n') --reader->position;
        return '\n';
    }

    unsigned extra;
    unsigned codepoint;
    if (first >= 0xc2 && first <= 0xdf) {
        extra = 1;
        codepoint = first & 0x1f;
    } else if (first >= 0xe0 && first <= 0xef) {
        extra = 2;
        codepoint = first & 0x0f;
    } else if (first >= 0xf0 && first <= 0xf4) {
        extra = 3;
        codepoint = first & 0x07;
    } else {
        return '?';
    }
    for (unsigned i = 0; i < extra; ++i) {
        int next = page_text__byte(reader);
        if (next < 0) return '?';
        if ((next & 0xc0) != 0x80) {
            --reader->position;
            return '?';
        }
        codepoint = (codepoint << 6) | (next & 0x3f);
    }
    if ((extra == 2 && codepoint < 0x800) || (extra == 3 && codepoint < 0x10000) ||
        (codepoint >= 0xd800 && codepoint <= 0xdfff) || codepoint > 0x10ffff) return '?';
    return (int)codepoint;
}

static void page_text__glyph(uint8_t *page, unsigned stride, unsigned x, unsigned y, unsigned scale, uint32_t codepoint) {
    if (codepoint == ' ') return;
    bruce_display_glyph_t glyph;
    if (!display__get_builtin_glyph(codepoint, &glyph) && !display__get_builtin_glyph('?', &glyph)) return;
    for (unsigned gy = 0; gy < glyph.height; ++gy) {
        uint8_t *row = page + (size_t)(y + gy * scale) * stride + x;
        for (unsigned gx = 0; gx < glyph.width; ++gx) {
            if (!(glyph.columns[gx] & (1u << gy))) continue;
            for (unsigned dy = 0; dy < scale; ++dy)
                memset(row + (size_t)dy * stride + gx * scale, 0, scale);
        }
    }
}

typedef struct {
    page_text_reader_t *reader;
    uint8_t *band;
    int character;
    unsigned width;
    unsigned scale;
    unsigned top;
    unsigned left;
    unsigned columns;
    unsigned lines;
    unsigned line_height;
} page_text_layout_t;

static page_text_layout_t page_text__layout(page_text_reader_t *reader, int character,
                                           unsigned width, unsigned height, unsigned scale) {
    unsigned top = height / 20;
    unsigned left = width / 10;
    unsigned line_height = TEXT_LINE_HEIGHT * scale;
    return (page_text_layout_t){
        .reader = reader, .character = character, .width = width, .scale = scale,
        .top = top, .left = left, .columns = (width - 2 * left) / (TEXT_CELL_WIDTH * scale),
        .lines = (height - 2 * top) / line_height, .line_height = line_height,
    };
}

/* Consume one wrapped line. A pending word stays in the reader when it wraps. */
static void page_text__line(page_text_layout_t *layout, uint8_t *band) {
    page_text_reader_t *reader = layout->reader;
    unsigned columns = layout->columns;
    unsigned column = 0;
    while (columns && reader->result == BRUCE_OK) {
        if (reader->word_index < reader->word_count) {
            unsigned remaining = reader->word_count - reader->word_index;
            if (column && remaining > columns - column) return;

            while (reader->word_index < reader->word_count) {
                uint32_t codepoint = reader->word[reader->word_index++];
                unsigned x = layout->left + column * TEXT_CELL_WIDTH * layout->scale;
                page_text__glyph(band, layout->width, x, 0, layout->scale, codepoint);
                ++column;
            }
        } else if (layout->character < 0) {
            return;
        } else if (layout->character == '\n') {
            layout->character = page_text__next(reader);
            return;
        } else if (layout->character == ' ' || layout->character == '\t') {
            if (column < columns) {
                column = layout->character == '\t' ? (column / 4 + 1) * 4 : column + 1;
                if (column > columns) column = columns;
            }
            layout->character = page_text__next(reader);
        } else {
            reader->word_index = 0;
            reader->word_count = 0;
            // Keep a complete word together when it fits. Split longer tokens at the page width.
            while (reader->word_count < columns && layout->character >= 0 &&
                   layout->character != ' ' && layout->character != '\t' && layout->character != '\n') {
                reader->word[reader->word_count++] = (uint32_t)layout->character;
                layout->character = page_text__next(reader);
            }
        }
    }
}

static bruce_result_t page_text__row(void *context, unsigned y, JSAMPROW *row) {
    page_text_layout_t *layout = context;
    unsigned end = layout->top + layout->lines * layout->line_height;
    if (y < layout->top || y >= end) {
        if (y == 0 || y == end) memset(layout->band, 255, layout->width);
        *row = layout->band;
        return BRUCE_OK;
    }

    unsigned offset = (y - layout->top) % layout->line_height;
    if (offset == 0) {
        memset(layout->band, 255, (size_t)layout->width * layout->line_height);
        page_text__line(layout, layout->band);
    }
    *row = layout->band + (size_t)offset * layout->width;
    return layout->reader->result;
}

static bruce_result_t page_text__open(const char *path, page_text_reader_t **out_reader, int *out_character) {
    page_text_reader_t *reader = memory__calloc(1, sizeof(*reader));
    if (!reader) return BRUCE_ERR_NO_MEMORY;

    bruce_result_t result = storage__open(path, BRUCE_STORAGE_OPEN_READ, &reader->file);
    if (result == BRUCE_OK) {
        int character = page_text__next(reader);
        if (character == 0xfeff) character = page_text__next(reader);
        result = reader->result;
        if (result == BRUCE_OK && character >= 0) {
            *out_reader = reader;
            *out_character = character;
            return BRUCE_OK;
        }
        (void)storage__close(reader->file);
        if (result == BRUCE_OK) result = BRUCE_ERR_INVALID_ARGUMENT;
    }
    memory__free(reader);
    return result;
}

bruce_result_t printers__text_preview_page(const char *path, unsigned width, unsigned height,
                                          unsigned scale, uint8_t *page) {
    if (scale < PRINTERS_TEXT_SCALE_MIN || scale > PRINTERS_TEXT_SCALE_MAX) return BRUCE_ERR_INVALID_ARGUMENT;
    page_text_reader_t *reader;
    int character;
    bruce_result_t result = page_text__open(path, &reader, &character);
    if (result != BRUCE_OK) return result;
    page_text_layout_t layout = page_text__layout(reader, character, width, height, scale);
    memset(page, 255, (size_t)width * height);
    for (unsigned line = 0; line < layout.lines && reader->result == BRUCE_OK; ++line) {
        page_text__line(&layout, page + (size_t)(layout.top + line * layout.line_height) * width);
    }
    result = reader->result;
    (void)storage__close(reader->file);
    memory__free(reader);
    return result;
}

bruce_result_t printers__text_jpeg(const char *path, const char *media, unsigned scale,
                                  printers__text_page_cb_t send_page, void *context) {
    if (scale < PRINTERS_TEXT_SCALE_MIN || scale > PRINTERS_TEXT_SCALE_MAX) return BRUCE_ERR_INVALID_ARGUMENT;
    unsigned width, height;
    printers__page_dimensions(media, &width, &height);
    page_text_reader_t *reader;
    int character;
    bruce_result_t result = page_text__open(path, &reader, &character);
    if (result != BRUCE_OK) return result;

    page_text_layout_t layout = page_text__layout(reader, character, width, height, scale);
    layout.band = (uint8_t *)memory__external_malloc_writable((size_t)width * layout.line_height);
    void *jpeg = (void *)memory__external_malloc_writable(PAGE_JPEG_CAPACITY);
    if (!layout.band || !jpeg) {
        result = BRUCE_ERR_NO_MEMORY;
        goto cleanup;
    }

    while ((layout.character >= 0 || reader->word_index < reader->word_count) && result == BRUCE_OK) {
        size_t size = 0;
        result = page_jpeg__encode(NULL, page_text__row, &layout, width, height, 0, jpeg, &size);
        if (result == BRUCE_OK) result = send_page(jpeg, size, context);
    }

cleanup:
    (void)memory__external_free(layout.band);
    (void)memory__external_free(jpeg);
    (void)storage__close(reader->file);
    memory__free(reader);
    return result;
}
