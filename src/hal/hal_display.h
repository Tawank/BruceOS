#pragma once

#include "hal.h"

/* A display panel. Core's display (src/core/display) draws RGB565 rectangles
 * through it; the driver turns them into what its panel takes. */

/* Read before each e-paper refresh. */
typedef struct {
    int dither;             /* BRUCE_DISPLAY_DITHER_* (core_sdk/config.h). */
    int full_refresh_every; /* Partial refreshes per pixel before a full one; 0: never. */
} hal_display_epaper_settings_t;

/* How the driver reaches its user; set before the first hal_device_get(). */
typedef struct {
    /* The last draw's pixels may be reused. From an ISR when the driver
     * sends them by DMA; true when that woke a higher-priority task. */
    bool (*draw_done)(void *context);
    /* E-paper: right before a refresh, from the panel's task, asks for what
     * changed since the last call (`all`: the whole frame), which it sends
     * back through draw. */
    void (*pull)(void *context, bool all);
    void (*epaper_settings)(void *context, hal_display_epaper_settings_t *out);
    void *context;
} hal_display_callbacks_t;

/* Operations of a HAL_CLASS_DISPLAY driver. The panel comes up with the
 * first hal_device_get() (driver `start`) and goes dark with the last put. */
typedef struct {
    void (*set_callbacks)(const hal_device_t *device, const hal_display_callbacks_t *callbacks);
    /* Pixels for columns x0..x1-1 and rows y0..y1-1, row after row. */
    bruce_result_t (*draw)(
        const hal_device_t *device, int x0, int y0, int x1, int y1, const uint16_t *pixels
    );
    /* 0-3, quarter turns; 1 and 3 swap width and height. */
    void (*set_rotation)(const hal_device_t *device, uint8_t rotation);
    bruce_result_t (*invert)(const hal_device_t *device, bool invert);
    bruce_result_t (*set_enabled)(const hal_device_t *device, bool enabled);
    /* E-paper only (NULL elsewhere): a frame is ready to pull; a full refresh
     * next; wait until what was drawn is on the panel; keep the panel as it is. */
    void (*frame_ready)(const hal_device_t *device);
    void (*full_refresh)(const hal_device_t *device);
    bruce_result_t (*wait_shown)(const hal_device_t *device, uint32_t timeout_ms);
    void (*freeze)(const hal_device_t *device, bool frozen);
    /* Heap capabilities (MALLOC_CAP_*) draw's pixels may be allocated
     * with; 0: internal DMA-capable RAM, which any panel takes. A driver
     * that copies them itself, or whose DMA reaches PSRAM, names PSRAM. */
    uint32_t transfer_caps;
} hal_display_api_t;

/* Each does nothing for a NULL or not-ready device (BRUCE_ERR_NOT_FOUND), or
 * an operation the driver doesn't have (BRUCE_OK: nothing to wait for). */
void hal_display_set_callbacks(const hal_device_t *device, const hal_display_callbacks_t *callbacks);
bruce_result_t
hal_display_draw(const hal_device_t *device, int x0, int y0, int x1, int y1, const uint16_t *pixels);
void hal_display_set_rotation(const hal_device_t *device, uint8_t rotation);
bruce_result_t hal_display_invert(const hal_device_t *device, bool invert);
bruce_result_t hal_display_set_enabled(const hal_device_t *device, bool enabled);
void hal_display_frame_ready(const hal_device_t *device);
void hal_display_full_refresh(const hal_device_t *device);
bruce_result_t hal_display_wait_shown(const hal_device_t *device, uint32_t timeout_ms);
void hal_display_freeze(const hal_device_t *device, bool frozen);
/* The driver's transfer_caps; 0 for a NULL or not-ready device. */
uint32_t hal_display_transfer_caps(const hal_device_t *device);
