#pragma once

#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

/** Paper dimensions and centered image bounds shared by printing and preview. */
void printers__page_dimensions(const char *media, unsigned *width, unsigned *height);
void printers__page_image_size(unsigned page_width, unsigned page_height, unsigned source_width,
                               unsigned source_height, unsigned scale, unsigned *width, unsigned *height);

/** Encode a centered image on a white page. Release output with memory__external_free(). */
bruce_result_t printers__page_jpeg(const char *path, const char *media, unsigned scale,
                                  const void **out_data, size_t *out_size);

/** Called once per encoded page. The JPEG buffer is reused after returning. */
typedef bruce_result_t (*printers__text_page_cb_t)(const void *data, size_t size, void *context);

enum { PRINTERS_TEXT_SCALE_MIN = 1, PRINTERS_TEXT_SCALE_MAX = 4 };

bruce_result_t printers__text_preview_page(const char *path, unsigned width, unsigned height,
                                          unsigned scale, uint8_t *page);
bruce_result_t printers__text_jpeg(const char *path, const char *media, unsigned scale,
                                  printers__text_page_cb_t send_page, void *context);
