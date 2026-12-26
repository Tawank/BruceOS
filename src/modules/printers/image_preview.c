#include "image_preview.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "page_jpeg.h"

#include "core_sdk/dialog.h"
#include "core_sdk/image.h"
#include "core_sdk/input.h"
#include "core_sdk/lvgl.h"
#include "core_sdk/memory.h"
#include "core_sdk/runtime.h"

typedef enum { PREVIEW_ACTIVE, PREVIEW_DECREASE, PREVIEW_SIZE, PREVIEW_INCREASE, PREVIEW_NEXT, PREVIEW_BACK }
    preview_action_t;

typedef struct {
    lv_image_dsc_t canvas;
    const image_bitmap_t *source;
    uint16_t *pixels;
    size_t pixel_capacity;
    unsigned paper_width;
    unsigned paper_height;
    unsigned source_width;
    unsigned source_height;
    unsigned scale;
    const char *text_path;
    uint8_t *text_page;
    bool text_dirty;
    bool preview_dirty;
    preview_action_t action;
    lv_obj_t *viewport;
    lv_obj_t *page;
    lv_obj_t *image;
    lv_obj_t *size_label;
} preview_t;

static bruce_result_t preview__choose_size(unsigned *scale) {
    const bruce_dialog_choice_t choices[] = {
        {.label = "Fit page"}, {.label = "75%"}, {.label = "50%"}, {.label = "25%"},
        {.label = "Custom size"}, {.label = "Back"},
    };
    const unsigned percentages[] = {100, 75, 50, 25};
    size_t selected = 0;
    bruce_result_t result = dialog__choice("Image size", "Relative to fit page", choices, 6, &selected);
    if (result != BRUCE_OK) return result;
    if (selected == 5) return BRUCE_ERR_CANCELLED;
    if (selected < 4) {
        *scale = percentages[selected];
        return BRUCE_OK;
    }

    char initial[8], text[8];
    snprintf(initial, sizeof(initial), "%u", *scale);
    result = dialog__number_input("Image size", "Percent of fit (1-100)", initial, text, sizeof(text));
    if (result != BRUCE_OK) return result;
    char *end;
    unsigned long value = strtoul(text, &end, 10);
    if (end == text || *end || value < 1 || value > 100) return BRUCE_ERR_INVALID_ARGUMENT;
    *scale = (unsigned)value;
    return BRUCE_OK;
}

static bruce_result_t preview__choose_text_size(unsigned *scale) {
    const bruce_dialog_choice_t choices[] = {
        {.label = "Small (1x)"}, {.label = "Normal (2x)"}, {.label = "Large (3x)"},
        {.label = "Extra large (4x)"}, {.label = "Back"},
    };
    size_t selected = *scale - 1;
    bruce_result_t result = dialog__choice("Text size", NULL, choices, 5, &selected);
    if (result != BRUCE_OK) return result;
    if (selected == 4) return BRUCE_ERR_CANCELLED;
    *scale = (unsigned)selected + 1;
    return BRUCE_OK;
}

static bruce_result_t preview__raster_text(preview_t *preview) {
    bruce_result_t result = printers__text_preview_page(preview->text_path, preview->paper_width,
                                                       preview->paper_height, preview->scale, preview->text_page);
    if (result == BRUCE_OK) preview->text_dirty = false;
    return result;
}

static void preview__draw_text(preview_t *preview, unsigned width, unsigned height) {
    // Average each source area so strokes remain visible at preview size.
    for (unsigned y = 0; y < height; ++y) {
        unsigned top = y * preview->paper_height / height;
        unsigned bottom = (y + 1) * preview->paper_height / height;
        if (bottom == top) ++bottom;
        for (unsigned x = 0; x < width; ++x) {
            unsigned left = x * preview->paper_width / width;
            unsigned right = (x + 1) * preview->paper_width / width;
            if (right == left) ++right;
            unsigned sum = 0;
            for (unsigned row = top; row < bottom; ++row) {
                const uint8_t *pixels = preview->text_page + (size_t)row * preview->paper_width;
                for (unsigned col = left; col < right; ++col) sum += pixels[col];
            }
            unsigned gray = sum / ((bottom - top) * (right - left));
            preview->pixels[(size_t)y * width + x] =
                (uint16_t)(((gray >> 3) << 11) | ((gray >> 2) << 5) | (gray >> 3));
        }
    }
}

static void preview__draw_image(preview_t *preview, unsigned width, unsigned height) {
    unsigned image_width, image_height;
    printers__page_image_size(width, height, preview->source_width, preview->source_height, preview->scale,
                              &image_width, &image_height);
    unsigned left = (width - image_width) / 2;
    unsigned top = (height - image_height) / 2;
    const image_bitmap_t *source = preview->source;
    memset(preview->pixels, 255, (size_t)width * height * sizeof(uint16_t));
    for (unsigned y = 0; y < image_height; ++y) {
        const uint16_t *src = source->pixels + (size_t)(y * source->height / image_height) * source->width;
        uint16_t *dst = preview->pixels + (size_t)(top + y) * width + left;
        for (unsigned x = 0; x < image_width; ++x) dst[x] = src[x * source->width / image_width];
    }
}

static bruce_result_t preview__update(preview_t *preview) {
    int32_t available_width = lv_obj_get_content_width(preview->viewport);
    int32_t available_height = lv_obj_get_content_height(preview->viewport);
    if (available_width < 1 || available_height < 1) return BRUCE_OK;

    unsigned width = (unsigned)available_width;
    unsigned height = (unsigned)available_height;
    if (width * preview->paper_height > height * preview->paper_width)
        width = height * preview->paper_width / preview->paper_height;
    else
        height = width * preview->paper_height / preview->paper_width;
    if (!width || !height) return BRUCE_OK;

    size_t size = (size_t)width * height * sizeof(uint16_t);
    lv_image_cache_drop(&preview->canvas);
    if (size > preview->pixel_capacity) {
        uint16_t *pixels = (uint16_t *)memory__external_malloc_writable(size);
        if (!pixels) return BRUCE_ERR_NO_MEMORY;
        (void)memory__external_free(preview->pixels);
        preview->pixels = pixels;
        preview->pixel_capacity = size;
    }
    if (preview->text_path) preview__draw_text(preview, width, height);
    else preview__draw_image(preview, width, height);
    preview->canvas = (lv_image_dsc_t){
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
            .w = width, .h = height, .stride = width * sizeof(uint16_t),
        },
        .data_size = size,
        .data = (const uint8_t *)preview->pixels,
    };
    lv_obj_set_size(preview->page, width, height);
    lv_image_set_src(preview->image, &preview->canvas);
    lv_label_set_text_fmt(preview->size_label, preview->text_path ? "%ux" : "%u%%", preview->scale);
    return BRUCE_OK;
}

static void preview__resize(lv_event_t *event) {
    preview_t *preview = lv_event_get_user_data(event);
    preview->preview_dirty = true;
}

static void preview__press(lv_event_t *event) {
    preview_t *preview = lv_event_get_user_data(event);
    preview_action_t action = (preview_action_t)(intptr_t)lv_obj_get_user_data(lv_event_get_target(event));
    if (preview->text_path && (action == PREVIEW_DECREASE || action == PREVIEW_INCREASE)) {
        unsigned old_scale = preview->scale;
        if (action == PREVIEW_DECREASE && old_scale > PRINTERS_TEXT_SCALE_MIN) --preview->scale;
        if (action == PREVIEW_INCREASE && old_scale < PRINTERS_TEXT_SCALE_MAX) ++preview->scale;
        preview->text_dirty |= preview->scale != old_scale;
    } else if (action == PREVIEW_DECREASE) {
        preview->scale = preview->scale > 5 ? preview->scale - 5 : 1;
        preview->preview_dirty = true;
    } else if (action == PREVIEW_INCREASE) {
        preview->scale = preview->scale < 95 ? preview->scale + 5 : 100;
        preview->preview_dirty = true;
    } else {
        preview->action = action;
    }
}

static void preview__build(preview_t *preview) {
    lv_obj_t *screen = lv_screen_active();
    lv_obj_set_flex_flow(screen, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(screen, 3, 0);
    lv_obj_set_style_pad_row(screen, 3, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    if (preview->text_path) {
        lv_obj_t *label = lv_label_create(screen);
        lv_obj_set_style_text_font(label, lvgl__font(1), 0);
        lv_label_set_text(label, "Text preview - page 1");
    }


    preview->viewport = lv_obj_create(screen);
    lv_obj_remove_style_all(preview->viewport);
    lv_obj_remove_flag(preview->viewport, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_width(preview->viewport, lv_pct(100));
    lv_obj_set_flex_grow(preview->viewport, 1);

    preview->page = lv_obj_create(preview->viewport);
    lv_obj_remove_style_all(preview->page);
    lv_obj_remove_flag(preview->page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(preview->page, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(preview->page, LV_OPA_COVER, 0);
    lv_obj_center(preview->page);

    preview->image = lv_image_create(preview->page);
    lv_obj_center(preview->image);

    lv_obj_t *controls = lv_obj_create(screen);
    lv_obj_remove_style_all(controls);
    lv_obj_remove_flag(controls, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(controls, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(controls, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(controls, 3, 0);

    const char *const labels[] = {"-", "100%", "+", "Next", "Back"};
    for (unsigned i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i) {
        preview_action_t action = (preview_action_t)(PREVIEW_DECREASE + i);
        lv_obj_t *button = lv_button_create(controls);
        lv_obj_set_height(button, 25);
        lv_obj_set_style_pad_all(button, 0, 0);
        lv_obj_set_flex_grow(button, 1);
        lv_obj_set_user_data(button, (void *)(intptr_t)action);
        lv_obj_add_event_cb(button, preview__press, LV_EVENT_CLICKED, preview);
        lv_obj_t *label = lv_label_create(button);
        lv_obj_set_style_text_font(label, lvgl__font(1), 0);
        lv_label_set_text(label, labels[i]);
        lv_obj_center(label);
        if (action == PREVIEW_SIZE) preview->size_label = label;
        if (action == PREVIEW_NEXT) lv_group_focus_obj(button);
    }

    lv_obj_add_event_cb(preview->viewport, preview__resize, LV_EVENT_SIZE_CHANGED, preview);
    lv_obj_update_layout(screen);
    preview->preview_dirty = true;
}

static bruce_result_t preview__run(preview_t *preview) {
    bruce_result_t result = lvgl__begin();
    if (result != BRUCE_OK) return result;
    preview->action = PREVIEW_ACTIVE;
    preview__build(preview);
    (void)input__flush();
    while (preview->action == PREVIEW_ACTIVE) {
        if (preview->text_dirty) {
            result = preview__raster_text(preview);
            if (result != BRUCE_OK) break;
            preview->preview_dirty = true;
        }
        if (preview->preview_dirty) {
            preview->preview_dirty = false;
            result = preview__update(preview);
            if (result != BRUCE_OK) break;
        }
        uint32_t wait = lvgl__step();
        bruce_input_event_t event;
        result = input__read(&event, wait < 100 ? wait : 100);
        if (result == BRUCE_OK) {
            if (event.type != BRUCE_INPUT_TOUCH && event.action == BRUCE_INPUT_PRESS &&
                (event.code == BRUCE_INPUT_CODE_BACK || event.code == BRUCE_INPUT_CODE_BUTTON_B)) {
                preview->action = PREVIEW_BACK;
            } else {
                lvgl__input(&event);
            }
        } else if (result == BRUCE_ERR_NOT_FOREGROUND) {
            result = runtime__delay(50);
            if (result != BRUCE_OK) break;
        } else if (result != BRUCE_ERR_TIMEOUT) {
            break;
        }
    }
    lvgl__end();
    if (preview->action == PREVIEW_BACK) return BRUCE_ERR_CANCELLED;
    return preview->action == PREVIEW_ACTIVE ? result : BRUCE_OK;
}

bruce_result_t printers__image_preview(const char *path, const char *media, unsigned *scale) {
    if (!runtime__is_gui_requested()) return preview__choose_size(scale);

    const bruce_image_draw_options_t options = {.fit = true, .background = BRUCE_COLOR_WHITE};
    image_bitmap_t bitmap = {0};
    bruce_result_t result = image__get_bitmap_from_file(path, &options, &bitmap);
    if (result != BRUCE_OK) return result;

    preview_t preview = {
        .source = &bitmap,
        .source_width = bitmap.source_width,
        .source_height = bitmap.source_height,
        .scale = *scale,
    };
    printers__page_dimensions(media, &preview.paper_width, &preview.paper_height);
    do {
        result = preview__run(&preview);
        if (result != BRUCE_OK || preview.action != PREVIEW_SIZE) break;
        result = preview__choose_size(&preview.scale);
        if (result == BRUCE_ERR_INVALID_ARGUMENT)
            dialog__message(BRUCE_DIALOG_ERROR, "Image size", "Enter a percentage from 1 to 100.");
        else if (result != BRUCE_OK && result != BRUCE_ERR_CANCELLED) break;
    } while (true);
    if (result == BRUCE_OK) *scale = preview.scale;
    (void)memory__external_free(preview.pixels);
    image__bitmap_release(&bitmap);
    return result;
}


bruce_result_t printers__text_preview(const char *path, const char *media, unsigned *scale) {
    if (!runtime__is_gui_requested()) return preview__choose_text_size(scale);

    preview_t preview = {.text_path = path, .scale = *scale};
    printers__page_dimensions(media, &preview.paper_width, &preview.paper_height);
    preview.text_page = (uint8_t *)memory__external_malloc_writable(
        (size_t)preview.paper_width * preview.paper_height
    );
    bruce_result_t result = BRUCE_ERR_NO_MEMORY;
    if (preview.text_page) {
        do {
            result = preview__raster_text(&preview);
            if (result != BRUCE_OK) break;
            result = preview__run(&preview);
            if (result != BRUCE_OK || preview.action != PREVIEW_SIZE) break;
            result = preview__choose_text_size(&preview.scale);
            if (result != BRUCE_OK && result != BRUCE_ERR_CANCELLED) break;
        } while (true);
    }
    if (result == BRUCE_OK) *scale = preview.scale;
    (void)memory__external_free(preview.pixels);
    (void)memory__external_free(preview.text_page);
    return result;
}
