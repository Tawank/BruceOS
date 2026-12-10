#include "display_driver.h"

#include "display_internal.h"

#include "core_sdk/config.h"

#include "esp_attr.h"
#include "esp_log.h"
#include "hal/hal_display.h"
#include "hal/hal_led.h"

#define TAG "bruce_display"

/* board.c's first display device (src/hal/drivers/display) and its
 * "backlight", an LED-class device; a board without one (a light switched
 * by a rail, or none) just can't dim. */
static const hal_device_t *s_display;
static const hal_device_t *s_backlight;
static bool s_started;

/* From the transfer ISR (lcd.c), which may run while flash is busy. */
static IRAM_ATTR bool display_driver__draw_done(void *context) {
    (void)context;
    return display_internal__on_transfer_done_from_isr();
}

#if CONFIG_BRUCE_DISPLAY_EPAPER && !CONFIG_BRUCE_QEMU_TEST_MODE
static void display_driver__pull(void *context, bool all) {
    (void)context;
    display_internal__epd_pull(all);
}
#endif

static void display_driver__epaper_settings(void *context, hal_display_epaper_settings_t *out) {
    (void)context;
    out->dither = config__get_display_dither();
    out->full_refresh_every = config__get_display_full_refresh_every();
}

static const hal_display_callbacks_t s_callbacks = {
    .draw_done = display_driver__draw_done,
#if CONFIG_BRUCE_DISPLAY_EPAPER && !CONFIG_BRUCE_QEMU_TEST_MODE
    .pull = display_driver__pull,
#endif
    .epaper_settings = display_driver__epaper_settings,
};

bruce_result_t display_driver__init(void) {
    s_display = hal_device_first(HAL_CLASS_DISPLAY);
    if (s_display == NULL) {
        ESP_LOGE(TAG, "no display in board.c");
        return BRUCE_ERR_NOT_FOUND;
    }
    hal_display_set_callbacks(s_display, &s_callbacks);
    bruce_result_t result = hal_device_get(s_display);
    if (result != BRUCE_OK) {
        ESP_LOGE(TAG, "%s failed to start", s_display->name);
        return result;
    }
    s_started = true;
    s_backlight = hal_device_find("backlight");
    return BRUCE_OK;
}

void display_driver__deinit(void) {
    (void)hal_led_set(s_backlight, 0);
    if (s_started) hal_device_put(s_display);
    s_started = false;
}

void display_driver__configure_rotation(uint8_t rotation) { hal_display_set_rotation(s_display, rotation); }

bruce_result_t display_driver__draw_bitmap(
    int x_start, int y_start, int x_end, int y_end, const bruce_display_color_t *pixels
) {
    return hal_display_draw(s_display, x_start, y_start, x_end, y_end, pixels);
}

void display_driver__set_backlight(uint8_t brightness) { (void)hal_led_set(s_backlight, brightness); }

void display_driver__fade_backlight(uint8_t brightness, uint32_t duration_ms) {
    (void)hal_led_fade(s_backlight, brightness, duration_ms);
}

bruce_result_t display_driver__invert(bool invert) { return hal_display_invert(s_display, invert); }

bruce_result_t display_driver__set_enabled(bool enabled) {
    return hal_display_set_enabled(s_display, enabled);
}

void display_driver__frame_ready(void) { hal_display_frame_ready(s_display); }

void display_driver__full_refresh(void) { hal_display_full_refresh(s_display); }

bruce_result_t display_driver__wait_shown(uint32_t timeout_ms) {
    return s_started ? hal_display_wait_shown(s_display, timeout_ms) : BRUCE_OK;
}

void display_driver__freeze(bool frozen) { hal_display_freeze(s_display, frozen); }

uint32_t display_driver__transfer_caps(void) { return hal_display_transfer_caps(s_display); }
