#include "desktop.h"

#include <stdio.h>

/* The taskbar's right side: the status icons, as in the launcher's status
 * bar, and the battery. */

#define BATTERY_LOW 15
#define BATTERY_W 17
#define BATTERY_H 9

/* A lightning bolt, 5 x 7, MSB first. */
static const uint8_t s_bolt[] = {0x18, 0x30, 0x60, 0xF8, 0x30, 0x60, 0xC0};

typedef struct {
    lv_image_dsc_t image;
    uint8_t pixels[];
} tray_bitmap_t;

static void tray__delete_bitmap(lv_event_t *event) { lv_free(lv_event_get_user_data(event)); }

/* A 1bpp bitmap, MSB first, `scale` times its size. */
static void tray__add_bitmap(lv_obj_t *parent, const uint8_t *bits, int width, int height, int scale, uint16_t color) {
    int w = width * scale, h = height * scale;
    tray_bitmap_t *bitmap = lv_malloc(sizeof(*bitmap) + (size_t)(w * h));
    if (bitmap == NULL) return;
    bitmap->image = (lv_image_dsc_t){
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = w, .h = h, .stride = w},
        .data_size = (uint32_t)(w * h),
        .data = bitmap->pixels,
    };
    int row_bytes = (width + 7) / 8;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int column = x / scale;
            bool set = bits[y / scale * row_bytes + column / 8] & (0x80 >> (column % 8));
            bitmap->pixels[y * w + x] = set ? 0xFF : 0x00;
        }
    }
    lv_obj_t *image = lv_image_create(parent);
    lv_obj_add_event_cb(image, tray__delete_bitmap, LV_EVENT_DELETE, bitmap);
    lv_obj_set_style_image_recolor(image, lvgl__color(color), 0);
    lv_obj_set_style_image_recolor_opa(image, LV_OPA_COVER, 0);
    lv_image_set_src(image, &bitmap->image);
}

static void tray__add_battery(desktop_t *desktop, int battery, bool charging) {
    int scale = desktop->scale;
    uint16_t color = !charging && battery <= BATTERY_LOW ? config__get_color_error() : config__get_color_text();
    if (charging) tray__add_bitmap(desktop->tray, s_bolt, 5, sizeof(s_bolt), scale, color);

    lv_obj_t *text = lv_label_create(desktop->tray);
    lv_label_set_text_fmt(text, "%d%%", battery);
    lv_obj_set_style_text_color(text, lvgl__color(color), 0);

    lv_obj_t *whole = desktop__box(desktop->tray);
    lv_obj_set_size(whole, (BATTERY_W + 2) * scale, BATTERY_H * scale);
    lv_obj_t *body = desktop__box(whole);
    lv_obj_set_size(body, BATTERY_W * scale, BATTERY_H * scale);
    lv_obj_set_style_border_width(body, scale, 0);
    lv_obj_set_style_border_color(body, lvgl__color(color), 0);
    int inner = (BATTERY_W - 4) * scale;
    int width = (battery * inner + 50) / 100;
    if (battery > 0 && width == 0) width = scale;
    lv_obj_t *fill = desktop__box(body);
    lv_obj_set_size(fill, width, (BATTERY_H - 4) * scale);
    lv_obj_set_pos(fill, scale, scale); /* Inside the border. */
    lv_obj_t *tip = desktop__box(whole);
    lv_obj_set_size(tip, 2 * scale, (BATTERY_H - 6) * scale);
    lv_obj_align(tip, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_t *const filled[] = {fill, tip};
    for (size_t i = 0; i < 2; ++i) {
        lv_obj_set_style_bg_opa(filled[i], LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(filled[i], lvgl__color(color), 0);
    }
}

void tray__create(desktop_t *desktop) {
    desktop->tray = desktop__box(desktop->panel);
    lv_obj_set_size(desktop->tray, LV_SIZE_CONTENT, LV_PCT(100));
    lv_obj_set_flex_flow(desktop->tray, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(desktop->tray, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(desktop->tray, 3 * desktop->scale, 0);
    lv_obj_set_style_pad_column(desktop->tray, 3 * desktop->scale, 0);
    desktop->tray_battery = -2; /* Not drawn yet. */
}

void tray__update(desktop_t *desktop) {
    size_t count = 0;
    uint32_t revision = 0;
    if (status_icon__list(NULL, 0, &count, &revision) != BRUCE_OK) return;
    int battery = device__get_battery();
    if (battery < 0) battery = -1;
    bool charging = battery >= 0 && device__is_charging();
    if (revision == desktop->tray_revision && battery == desktop->tray_battery &&
        charging == desktop->tray_charging) {
        return;
    }
    desktop->tray_revision = revision;
    desktop->tray_battery = battery;
    desktop->tray_charging = charging;

    lv_obj_clean(desktop->tray);
    int room = desktop->width * 2 / 5; /* The apps, battery and clock need the rest. */
    for (size_t i = 0; i < count; ++i) {
        bruce_status_icon_t icon;
        if (status_icon__get(i, &icon, NULL) != BRUCE_OK) continue;
        room -= (icon.width + 3) * desktop->scale;
        if (room < 0) break;
        tray__add_bitmap(
            desktop->tray, icon.bitmap, icon.width, icon.height, desktop->scale, config__get_color_text()
        );
    }
    if (battery >= 0) tray__add_battery(desktop, battery, charging);
    panel__update(desktop); /* The names may have room now, or no more. */
}
