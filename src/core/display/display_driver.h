#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "core_sdk/display.h"

/* Core's side of board.c's display and backlight (src/hal). */
bruce_result_t display_driver__init(void);
void display_driver__deinit(void);
void display_driver__configure_rotation(uint8_t rotation);
bruce_result_t display_driver__draw_bitmap(
    int x_start, int y_start, int x_end, int y_end, const bruce_display_color_t *pixels
);
void display_driver__set_backlight(uint8_t brightness);
void display_driver__fade_backlight(uint8_t brightness, uint32_t duration_ms);
bruce_result_t display_driver__invert(bool invert);
bruce_result_t display_driver__set_enabled(bool enabled);

/* E-paper (no-ops on an LCD): a presented frame is waiting in the
 * framebuffer, for the panel task to pull before its next refresh; a full
 * refresh next; see display__wait_shown() and display__freeze(). */
void display_driver__frame_ready(void);
void display_driver__full_refresh(void);
bruce_result_t display_driver__wait_shown(uint32_t timeout_ms);
void display_driver__freeze(bool frozen);
/* Heap capabilities draw_bitmap()'s pixels may come from; 0: the default. */
uint32_t display_driver__transfer_caps(void);
