#pragma once

/**
 * @brief Screen drawing and display settings.
 *
 * This is the Core-side implementation of the JavaScript `display.*`
 * surface used by the bjs_interpreter. It is intentionally small and
 * immediate-mode: buffered drawing updates a Core-owned framebuffer and is
 * sent to the LCD when a frame is presented; direct drawing is streamed to
 * the panel immediately. GUI processes render in process-local coordinates
 * into a Core-assigned fullscreen or tiled viewport. Hidden processes see a
 * zero-sized viewport and drawing is a successful no-op.
 *
 * All coordinates are logical and respect the current rotation set by
 * display__set_rotation(). The framebuffer is stored in the logical
 * orientation for the current rotation; the ST7789 controller maps it to
 * the physical panel via esp_lcd_panel_swap_xy() / esp_lcd_panel_mirror().
 * The default rotation is set per board by
 * CONFIG_BRUCE_DISPLAY_DEFAULT_ROTATION (see src/Kconfig.projbuild and
 * boards/<board>/sdkconfig.defaults).
 *
 * Not permission-gated.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"
#include "core_sdk/process.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Common RGB565 colors. */
#define BRUCE_COLOR_BLACK 0x0000
#define BRUCE_COLOR_NAVY 0x000F
#define BRUCE_COLOR_DARKGREEN 0x03E0
#define BRUCE_COLOR_DARKCYAN 0x03EF
#define BRUCE_COLOR_MAROON 0x7800
#define BRUCE_COLOR_PURPLE 0x780F
#define BRUCE_COLOR_OLIVE 0x7BE0
#define BRUCE_COLOR_LIGHTGREY 0xC618
#define BRUCE_COLOR_DARKGREY 0x7BEF
#define BRUCE_COLOR_BLUE 0x001F
#define BRUCE_COLOR_GREEN 0x07E0
#define BRUCE_COLOR_CYAN 0x07FF
#define BRUCE_COLOR_RED 0xF800
#define BRUCE_COLOR_MAGENTA 0xF81F
#define BRUCE_COLOR_YELLOW 0xFFE0
#define BRUCE_COLOR_WHITE 0xFFFF
#define BRUCE_COLOR_ORANGE 0xFD20
#define BRUCE_COLOR_TRANSPARENT 0x10000

typedef uint16_t bruce_display_color_t;

#define BRUCE_DISPLAY_MAX_TILES 4    /* Apps side by side, see display__set_tiles(). */
#define BRUCE_DISPLAY_MAX_WINDOWS 8  /* Apps in windows. */
#define BRUCE_DISPLAY_MAX_LAYERS 20  /* Entries with windows, the caller's own included. */

typedef struct {
    int16_t x;
    int16_t y;
    int16_t width;
    int16_t height;
} bruce_display_rect_t;

typedef struct {
    bruce_process_id_t process_id;
    bruce_display_rect_t rect;
} bruce_display_tile_t;

/* -------------------------------------------------------------------------- */
/* Screen dimensions and colors                                               */
/* -------------------------------------------------------------------------- */

/** @brief Width of the caller's current viewport, or zero while hidden. */
int display__width(void);

/** @brief Height of the caller's current viewport, or zero while hidden. */
int display__height(void);

/**
 * @brief True on e-paper panels: black and white only, and every visible
 * change costs a slow screen refresh, so avoid animations and ticking
 * seconds.
 */
bool display__is_epaper(void);

/**
 * @brief The user's UI scale, 1-4 (Config > Display & UI > Text size): a
 * dense panel sets it so text reads at the size it would on a 240-320 px
 * screen. Multiply text sizes, row heights and spacing by it; the system's
 * dialogs and window chrome already do.
 */
int display__ui_scale(void);

/** @brief E-paper only: redraws the whole panel now, clearing ghosting. */
void display__full_refresh(void);

/**
 * @brief Waits until the panel shows everything presented so far.
 *
 * Returns at once on LCDs. On e-paper it waits for the next panel refresh,
 * up to timeout_ms (BRUCE_ERR_TIMEOUT).
 */
bruce_result_t display__wait_shown(uint32_t timeout_ms);

/**
 * @brief Full physical screen width, independent of the caller's own viewport.
 *
 * (which may be smaller, tiled, or zero while hidden/background). Meant for
 * positioning an overlay (see "Overlays" below): an overlay owner commonly
 * has no normal viewport of its own to measure against. Zero before
 * display__init().
 */
int display__screen_width(void);

/**
 * @brief Full physical screen height, independent of the caller's own viewport.
 *
 * (which may be smaller, tiled, or zero while hidden/background). Meant for
 * positioning an overlay (see "Overlays" below): an overlay owner commonly
 * has no normal viewport of its own to measure against. Zero before
 * display__init().
 */
int display__screen_height(void);

/**
 * @brief Convert 8-bit RGB components to an RGB565 color value.
 *
 * @param r Red component, 0-255.
 * @param g Green component, 0-255.
 * @param b Blue component, 0-255.
 */
bruce_display_color_t display__color565(uint8_t r, uint8_t g, uint8_t b);

/* -------------------------------------------------------------------------- */
/* Screen fill / clear                                                        */
/* -------------------------------------------------------------------------- */

/**
 * @brief Fill the entire logical screen with `color`.
 *
 * @param color Fill color.
 */
bruce_result_t display__fill_screen(bruce_display_color_t color);

/** @brief Fill the screen with the current background color (black by default). */
bruce_result_t display__clear(void);

/* -------------------------------------------------------------------------- */
/* Text state and output                                                      */
/* -------------------------------------------------------------------------- */

/**
 * @brief Set the foreground color used by subsequent text and bitmap drawing.
 *
 * @param color New foreground color.
 */
bruce_result_t display__set_text_color(bruce_display_color_t color);

/**
 * @brief Limits all drawing to a rectangle of the caller's viewport until
 * display__clear_clip(), e.g. to draw a list row cut off at the list's edge.
 */
bruce_result_t display__set_clip(int16_t x, int16_t y, int16_t width, int16_t height);

/** @brief Removes the rectangle set by display__set_clip(). */
bruce_result_t display__clear_clip(void);

/**
 * @brief Set the background color used for erasing behind text.
 *
 * Pass a value >= 0x10000 (e.g. BRUCE_COLOR_TRANSPARENT) for transparent
 * background rendering; otherwise the background rectangle is filled. The
 * parameter is 32-bit so the transparent sentinel fits.
 *
 * @param color New background color, or a value >= 0x10000 for transparent.
 */
bruce_result_t display__set_text_bg_color(uint32_t color);

/**
 * @brief Text size multiplier (1 = native character cells, 2 = 2x that, ...).
 *
 * Clamped to 0.1..8. Values below 1 downscale the native glyph bitmap
 * (nearest-pixel, not antialiased) instead of upscaling it -- since the
 * built-in font is only 5px wide to start with, legibility drops off fast
 * below ~0.5 and glyphs may fall back to a solid dot rather than a hollow
 * box at the smallest sizes. See display__get_font_metrics() for the native
 * cell size.
 *
 * @param size New text size multiplier (clamped to 0.1..8).
 */
bruce_result_t display__set_text_size(float size);

/**
 * @brief Position the text cursor in logical coordinates.
 *
 * @param x New cursor X position.
 * @param y New cursor Y position.
 */
bruce_result_t display__set_cursor(int16_t x, int16_t y);

/**
 * @brief Read the current text cursor position in logical coordinates.
 *
 * @param x Receives the cursor X position.
 * @param y Receives the cursor Y position.
 */
bruce_result_t display__get_cursor(int16_t *x, int16_t *y);

/**
 * @brief Print a NUL-terminated UTF-8 string at the cursor and advance the cursor.
 *
 * @param text Text to print.
 */
bruce_result_t display__print(const char *text);

/**
 * @brief Same as display__print() but appends a newline.
 *
 * @param text Text to print.
 */
bruce_result_t display__println(const char *text);

/**
 * @brief Draw a single-line string with (x, y) at its left edge.
 *
 * @param text Text to draw.
 * @param x Left edge X position.
 * @param y Y position.
 */
bruce_result_t display__draw_string(const char *text, int16_t x, int16_t y);

/**
 * @brief Draw a single-line string horizontally centered on x.
 *
 * @param text Text to draw.
 * @param x X position to center the text on.
 * @param y Y position.
 */
bruce_result_t display__draw_centre_string(const char *text, int16_t x, int16_t y);

/**
 * @brief Draw a single-line string with its right edge at x.
 *
 * @param text Text to draw.
 * @param x Right edge X position.
 * @param y Y position.
 */
bruce_result_t display__draw_right_string(const char *text, int16_t x, int16_t y);

/**
 * @brief The active font's fixed advance width/height, in px, before text_size scaling.
 *
 * (scale by the value passed to display__set_text_size() to get
 * on-screen pixels). Every built-in font is monospace today, so this
 * single width/height pair is exact for any string; callers doing their
 * own layout math (row heights, column counts, cursor placement) should
 * use this instead of a hardcoded guess, so they stay correct if the
 * active font ever changes.
 *
 * @param out_char_width Receives the character cell width in px.
 * @param out_char_height Receives the character cell height in px.
 */
bruce_result_t display__get_font_metrics(int16_t *out_char_width, int16_t *out_char_height);

/** Built-in monochrome glyph, column-major with the top row in bit 0. */
typedef struct {
    uint16_t columns[5];
    uint8_t width, height, advance;
} bruce_display_glyph_t;

/** Reads the built-in bitmap font without drawing or claiming the display. */
bool display__get_builtin_glyph(uint32_t codepoint, bruce_display_glyph_t *out);


/* -------------------------------------------------------------------------- */
/* Primitive drawing                                                          */
/* -------------------------------------------------------------------------- */

/**
 * @brief Draw a single pixel.
 *
 * @param x X position.
 * @param y Y position.
 * @param color Pixel color.
 */
bruce_result_t display__draw_pixel(int16_t x, int16_t y, bruce_display_color_t color);

/**
 * @brief Draw a line between two points.
 *
 * @param x0 First point's X position.
 * @param y0 First point's Y position.
 * @param x1 Second point's X position.
 * @param y1 Second point's Y position.
 * @param color Line color.
 */
bruce_result_t
display__draw_line(int16_t x0, int16_t y0, int16_t x1, int16_t y1, bruce_display_color_t color);

/**
 * @brief Draw a rectangle outline.
 *
 * @param x Left edge X position.
 * @param y Top edge Y position.
 * @param w Width.
 * @param h Height.
 * @param color Outline color.
 */
bruce_result_t display__draw_rect(int16_t x, int16_t y, int16_t w, int16_t h, bruce_display_color_t color);

/**
 * @brief Draw a filled rectangle.
 *
 * @param x Left edge X position.
 * @param y Top edge Y position.
 * @param w Width.
 * @param h Height.
 * @param color Fill color.
 */
bruce_result_t display__fill_rect(int16_t x, int16_t y, int16_t w, int16_t h, bruce_display_color_t color);

/**
 * @brief Draw a circle outline.
 *
 * @param x Center X position.
 * @param y Center Y position.
 * @param r Radius.
 * @param color Outline color.
 */
bruce_result_t display__draw_circle(int16_t x, int16_t y, int16_t r, bruce_display_color_t color);

/**
 * @brief Draw a filled circle.
 *
 * @param x Center X position.
 * @param y Center Y position.
 * @param r Radius.
 * @param color Fill color.
 */
bruce_result_t display__fill_circle(int16_t x, int16_t y, int16_t r, bruce_display_color_t color);

/**
 * @brief Draw a circular arc.
 *
 * Angles use the legacy Bruce convention: zero degrees is at six o'clock
 * and values increase clockwise. An end angle less than the start angle
 * wraps through zero; a range of 360 degrees draws a full circle.
 *
 * @param x Center X position.
 * @param y Center Y position.
 * @param r Radius.
 * @param start_angle Start angle in degrees (0 = six o'clock, clockwise).
 * @param end_angle End angle in degrees.
 * @param color Arc color.
 */
bruce_result_t display__draw_arc(
    int16_t x, int16_t y, int16_t r, int16_t start_angle, int16_t end_angle, bruce_display_color_t color
);

/**
 * @brief Draw a triangle outline.
 *
 * @param x0 First vertex X position.
 * @param y0 First vertex Y position.
 * @param x1 Second vertex X position.
 * @param y1 Second vertex Y position.
 * @param x2 Third vertex X position.
 * @param y2 Third vertex Y position.
 * @param color Outline color.
 */
bruce_result_t display__draw_triangle(
    int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2, bruce_display_color_t color
);

/**
 * @brief Draw a filled triangle.
 *
 * @param x0 First vertex X position.
 * @param y0 First vertex Y position.
 * @param x1 Second vertex X position.
 * @param y1 Second vertex Y position.
 * @param x2 Third vertex X position.
 * @param y2 Third vertex Y position.
 * @param color Fill color.
 */
bruce_result_t display__fill_triangle(
    int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t x2, int16_t y2, bruce_display_color_t color
);

/**
 * @brief Draw a rounded-rectangle outline.
 *
 * @param x Left edge X position.
 * @param y Top edge Y position.
 * @param w Width.
 * @param h Height.
 * @param r Corner radius.
 * @param color Outline color.
 */
bruce_result_t
display__draw_round_rect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, bruce_display_color_t color);

/**
 * @brief Draw a filled rounded rectangle.
 *
 * @param x Left edge X position.
 * @param y Top edge Y position.
 * @param w Width.
 * @param h Height.
 * @param r Corner radius.
 * @param color Fill color.
 */
bruce_result_t
display__fill_round_rect(int16_t x, int16_t y, int16_t w, int16_t h, int16_t r, bruce_display_color_t color);

/**
 * @brief Draw a line `width` pixels thick with round ends.
 *
 * A width of 1 or less draws a plain display__draw_line().
 *
 * @param x0 Start X position.
 * @param y0 Start Y position.
 * @param x1 End X position.
 * @param y1 End Y position.
 * @param width Line thickness in pixels.
 * @param color Line color.
 */
bruce_result_t display__draw_wide_line(
    int16_t x0, int16_t y0, int16_t x1, int16_t y1, int16_t width, bruce_display_color_t color
);

/**
 * @brief Fill a rectangle with a linear gradient between two colors.
 *
 * @param x Left edge X position.
 * @param y Top edge Y position.
 * @param w Width.
 * @param h Height.
 * @param color1 Color at the left (or top) edge.
 * @param color2 Color at the right (or bottom) edge.
 * @param vertical true for top to bottom, false for left to right.
 */
bruce_result_t display__fill_rect_gradient(
    int16_t x, int16_t y, int16_t w, int16_t h, bruce_display_color_t color1, bruce_display_color_t color2,
    bool vertical
);

/* -------------------------------------------------------------------------- */
/* Bitmaps                                                                    */
/* -------------------------------------------------------------------------- */

/**
 * @brief Draw a 1bpp MSB-first bitmap.
 *
 * Each row is byte-aligned; a set bit draws `color`, a clear bit draws the
 * current background color (or is skipped when the background is
 * transparent).
 *
 * @param x Left edge X position.
 * @param y Top edge Y position.
 * @param bitmap 1bpp MSB-first, byte-aligned-per-row bitmap data.
 * @param w Bitmap width in pixels.
 * @param h Bitmap height in pixels.
 * @param color Color drawn for each set bit.
 */
bruce_result_t display__draw_bitmap(
    int16_t x, int16_t y, const uint8_t *bitmap, int16_t w, int16_t h, bruce_display_color_t color
);

/**
 * @brief Draw a 1bpp XBM bitmap.
 *
 * Each row is byte-aligned; a set bit draws `color`, a clear bit is
 * transparent.
 *
 * @param x Left edge X position.
 * @param y Top edge Y position.
 * @param bitmap 1bpp XBM, byte-aligned-per-row bitmap data.
 * @param w Bitmap width in pixels.
 * @param h Bitmap height in pixels.
 * @param color Color drawn for each set bit.
 */
bruce_result_t display__draw_xbitmap(
    int16_t x, int16_t y, const uint8_t *bitmap, int16_t w, int16_t h, bruce_display_color_t color
);

/**
 * @brief Draw a raw RGB565 bitmap from `bitmap` (width * height * 2 bytes).
 *
 * @param x Left edge X position.
 * @param y Top edge Y position.
 * @param bitmap Raw RGB565 pixel data, width * height * 2 bytes.
 * @param w Bitmap width in pixels.
 * @param h Bitmap height in pixels.
 */
bruce_result_t display__draw_rgb_bitmap(int16_t x, int16_t y, const uint16_t *bitmap, int16_t w, int16_t h);

/**
 * @brief Draw a 1bpp MSB-first bitmap of `w` x `h` pixels scaled to `dw` x `dh`.
 *
 * Using nearest-neighbor sampling. A set bit draws `color`; a clear bit is
 * transparent. This is the fast path for built-in icons (see icon.h): pure
 * integer math, no parsing, no extra RAM.
 *
 * @param x Left edge X position.
 * @param y Top edge Y position.
 * @param bitmap 1bpp MSB-first, byte-aligned-per-row bitmap data.
 * @param w Source bitmap width in pixels.
 * @param h Source bitmap height in pixels.
 * @param dw Destination (scaled) width in pixels.
 * @param dh Destination (scaled) height in pixels.
 * @param color Color drawn for each set bit.
 */
bruce_result_t display__draw_bitmap_scaled(
    int16_t x, int16_t y, const uint8_t *bitmap, int16_t w, int16_t h, int16_t dw, int16_t dh,
    bruce_display_color_t color
);

/* -------------------------------------------------------------------------- */
/* Display control                                                            */
/* -------------------------------------------------------------------------- */

/**
 * @brief Set rotation: 0 = native, 1 = 90deg clockwise, 2 = 180, 3 = 270.
 *
 * @param rotation New rotation (0..3).
 */
bruce_result_t display__set_rotation(uint8_t rotation);

/** @brief Return the current rotation (0..3). */
uint8_t display__get_rotation(void);

/**
 * @brief Copies the composed RGB565 framebuffer for remote display tools.
 *
 * Pass NULL with capacity 0 to query dimensions and required pixel count.
 * Returns BRUCE_ERR_UNSUPPORTED when buffered rendering is disabled.
 *
 * @param pixels Buffer to receive RGB565 pixel data, or NULL to only query dimensions.
 * @param capacity Number of pixels the pixels buffer can hold.
 * @param out_width Receives the framebuffer width in pixels.
 * @param out_height Receives the framebuffer height in pixels.
 * @param out_pixel_count Receives the total pixel count required.
 */
bruce_result_t display__snapshot(
    uint16_t *pixels,
    size_t capacity,
    uint16_t *out_width,
    uint16_t *out_height,
    size_t *out_pixel_count
);

/**
 * @brief Invert the panel colors (independent of color_inverted config).
 *
 * @param invert True to invert, false to restore normal colors.
 */
bruce_result_t display__invert_display(bool invert);

/**
 * @brief Set backlight brightness, 0..255. Persists via config__set_display_brightness().
 *
 * @param brightness New backlight brightness (0..255).
 */
bruce_result_t display__set_brightness(uint8_t brightness);

/** @brief Return the current backlight brightness, 0..255. */
uint8_t display__get_brightness(void);

/**
 * @brief Turn the panel display on or off (backlight is controlled separately).
 *
 * @param on True to turn the panel on, false to turn it off.
 */
bruce_result_t display__display_on_off(bool on);

/**
 * @brief Display rendering modes, from most capable/RAM-hungry to leanest.
 *
 * BRUCE_DISPLAY_MODE_BUFFERED_DMA is the default: drawing goes to an
 * off-screen framebuffer allocated in DMA-capable RAM. BRUCE_DISPLAY_MODE_BUFFERED
 * keeps the off-screen framebuffer but drops its DMA capability (see the
 * "DMA Buf" setting in Display & UI settings). BRUCE_DISPLAY_MODE_DIRECT drops
 * the framebuffer entirely: draw calls go straight to the panel, freeing the
 * framebuffer's RAM at the cost of visible partial-frame updates while
 * drawing (see display__request_render_mode()).
 */
typedef enum {
    BRUCE_DISPLAY_MODE_BUFFERED_DMA = 0,
    BRUCE_DISPLAY_MODE_BUFFERED,
    BRUCE_DISPLAY_MODE_DIRECT,
} bruce_display_render_mode_t;

/**
 * @brief Requests the display be at `mode` (or a leaner one another caller
 * also wants) for as long as the calling process needs it.
 *
 * Entirely at runtime, no reboot required. Meant to be called by a
 * memory-hungry ELF/JS app (an emulator, a game with a large asset set,
 * ...) right before it starts allocating, to hand back the RAM a
 * buffered/DMA framebuffer would otherwise hold for the whole time the app
 * runs -- or use memory__reclaim(), which calls this on your behalf and
 * only if it's actually enough to cover what you're about to allocate.
 *
 * Each process may hold at most one request at a time; calling this again
 * replaces the calling process's own request. The display's actual mode is
 * always the leanest one requested by any live caller, so one process
 * asking for BRUCE_DISPLAY_MODE_DIRECT is never undone by another asking for
 * BRUCE_DISPLAY_MODE_BUFFERED. Requesting BRUCE_DISPLAY_MODE_BUFFERED_DMA
 * releases the calling process's request (equivalent to
 * display__release_render_mode()). A request is released automatically if
 * the requesting process exits or is killed without releasing it itself.
 *
 * Fails with BRUCE_ERR_BUSY while any process has an active (begun but not
 * yet presented) frame.
 *
 * @param mode Leanest rendering mode the calling process is willing to accept.
 */
bruce_result_t display__request_render_mode(bruce_display_render_mode_t mode);

/**
 * @brief Releases the calling process's own display__request_render_mode() request, if any.
 *
 * A no-op if the calling process holds no request. The display's mode drops
 * back to the leanest one still requested by another live caller, or to
 * BRUCE_DISPLAY_MODE_BUFFERED_DMA if none remain.
 */
bruce_result_t display__release_render_mode(void);

/**
 * @brief Returns how many bytes the display's current rendering buffers are using.
 *
 * Includes the off-screen framebuffer (buffered modes only) and its
 * transfer/direct-mode scratch buffer. Falls as rendering mode gets leaner;
 * see display__request_render_mode(). Zero if the display isn't initialized.
 */
size_t display__buffer_footprint(void);

/* -------------------------------------------------------------------------- */
/* Framebuffer flush                                                          */
/* -------------------------------------------------------------------------- */

/**
 * @brief Lease the caller's current viewport for one complete frame.
 *
 * In direct mode, drawing is visible before the frame is presented.
 */
bruce_result_t display__begin_frame(void);

/**
 * @brief Present an active frame and wait until its LCD transfer completes.
 *
 * Direct mode has no retained frame to transfer, but still completes the
 * lease and draws an active notification over the caller's viewport.
 */
bruce_result_t display__present(void);

/**
 * @brief Present an active frame, sending only part of the viewport to the panel.
 *
 * For a caller that redrew only that part: the rest of the panel keeps what
 * it showed. Full-width rectangles transfer fastest (their rows are one
 * block of the framebuffer). Direct mode behaves as display__present().
 *
 * @param x Left edge, in viewport pixels.
 * @param y Top edge, in viewport pixels.
 * @param width Width; clipped to the viewport.
 * @param height Height; clipped to the viewport.
 */
bruce_result_t display__present_rect(int16_t x, int16_t y, int16_t width, int16_t height);

/**
 * @brief Presents what the caller drew outside a frame since its last present.
 *
 * For runtimes hosting scripts that draw without frames (legacy Bruce JS):
 * call it where the script waits, so its drawing reaches the panel. A no-op
 * while a frame is active or when nothing was drawn.
 *
 * @note Built-in modules only; not exported to ELF.
 */
bruce_result_t display__present_pending(void);

/** @brief True when the caller's visible viewport moved or reappeared since its last frame. */
bool display__viewport_changed(void);

/**
 * @brief Blocks while the caller is in the background.
 *
 * Returns true when the caller should redraw: it is foreground again, or its
 * background viewport changed (e.g. it was tiled into the process preview).
 * Called in the foreground (it came back before this ran), true only if
 * its screen was away since its last frame. Returns false otherwise, e.g.
 * after a dialog was cancelled by Back, or while stopping.
 */
bool display__await_redraw(void);

/**
 * @brief Shows background apps on parts of the caller's screen: the process preview's tiles, a desktop's windows.
 *
 * `tiles` goes from the bottom to the top. An entry with a process_id shows
 * that app; one with BRUCE_PROCESS_ID_INVALID shows the caller's own pixels
 * there, over the entries before it: a window's frame (listed before its
 * app), a taskbar or a menu. Call it again with the whole list on every
 * change; 0 entries end it, as does another process coming to the foreground.
 *
 * Without overlaps and entries of the caller's, up to BRUCE_DISPLAY_MAX_TILES
 * apps draw straight to the screen, and each redraws on every call.
 *
 * Otherwise they are windows, which may also reach off the screen. Each app
 * then draws into PSRAM of its own, so it redraws only when its size changes,
 * not when it is moved or uncovered, and it reads input as if it were in
 * front: nothing until input__forward() sends it some. The caller draws its
 * screen as usual; the windows appear over it with its next frame. While
 * windows are up, a GUI app that the caller or an app in them starts in the
 * foreground starts in the background instead, and runs once it is in a
 * window (or in front): find it with process__list() and add it. An entry of
 * the caller's alone is enough for that.
 *
 * Returns BRUCE_ERR_NOT_FOREGROUND unless the caller is in front,
 * BRUCE_ERR_NOT_FOUND if an app isn't a background GUI process, and for
 * windows BRUCE_ERR_UNSUPPORTED without a framebuffer (direct rendering) or
 * BRUCE_ERR_NO_MEMORY, which changes nothing.
 *
 * @param tiles Rectangles in screen pixels, the lowest first; one per app.
 * @param count Number of entries, up to BRUCE_DISPLAY_MAX_LAYERS, at most BRUCE_DISPLAY_MAX_WINDOWS of them
 * apps.
 * @permission process, input
 */
bruce_result_t display__set_tiles(const bruce_display_tile_t *tiles, size_t count);

/* -------------------------------------------------------------------------- */
/* Overlays                                                                   */
/* -------------------------------------------------------------------------- */

/**
 * @brief Overlays: a generic always-on-top drawing surface any process may create.
 *
 * For a menu, notification, HUD, etc. Overlays are composed into every
 * presented frame (buffered mode: into transfer scratch rows; direct mode:
 * painted right after the underlying content) without ever touching
 * another process's framebuffer region or requiring the screen-wide lock,
 * so drawing an overlay never contends with whatever else is being drawn
 * underneath it.
 *
 * Only the owning process may draw into, move, show, hide, or destroy its
 * own overlay. An overlay is automatically destroyed when its owning
 * process exits. There is no explicit z-order API in v1: overlays
 * composite in creation order, later-created on top of earlier ones.
 */

#define BRUCE_DISPLAY_MAX_OVERLAYS 8

typedef uint32_t bruce_display_overlay_id_t;
#define BRUCE_DISPLAY_OVERLAY_ID_INVALID ((bruce_display_overlay_id_t)0)

/**
 * @brief Creates a hidden overlay at `x, y` sized `w` x `h`.
 *
 * Must fit on the physical screen. Returns BRUCE_ERR_RESOURCE_LIMIT once
 * BRUCE_DISPLAY_MAX_OVERLAYS are live.
 *
 * @param x Overlay origin X position.
 * @param y Overlay origin Y position.
 * @param w Overlay width.
 * @param h Overlay height.
 * @param out_overlay Receives the new overlay's id.
 */
bruce_result_t
display__overlay_create(int16_t x, int16_t y, int16_t w, int16_t h, bruce_display_overlay_id_t *out_overlay);

/**
 * @brief Destroys an overlay early. Also happens automatically on process exit.
 *
 * @param overlay Overlay to destroy.
 */
bruce_result_t display__overlay_destroy(bruce_display_overlay_id_t overlay);

/**
 * @brief Shows an overlay without destroying it.
 *
 * Content persists while hidden. Idempotent.
 *
 * @param overlay Overlay to show.
 */
bruce_result_t display__overlay_show(bruce_display_overlay_id_t overlay);

/**
 * @brief Hides an overlay without destroying it.
 *
 * Content persists while hidden. Idempotent.
 *
 * @param overlay Overlay to hide.
 */
bruce_result_t display__overlay_hide(bruce_display_overlay_id_t overlay);

/**
 * @brief Repositions an overlay's on-screen origin; size is fixed at creation.
 *
 * @param overlay Overlay to move.
 * @param x New origin X position.
 * @param y New origin Y position.
 */
bruce_result_t display__overlay_move(bruce_display_overlay_id_t overlay, int16_t x, int16_t y);

/**
 * @brief Opens a drawing session on `overlay` for the calling (owning) process.
 *
 * While open, every display__* draw call below (fill_rect, draw_string,
 * draw_bitmap, ...) plus display__width()/display__height() target the
 * overlay's own w x h buffer in overlay-local coordinates instead of the
 * caller's normal viewport. Sessions do not nest.
 *
 * @param overlay Overlay to begin drawing into.
 */
bruce_result_t display__overlay_begin(bruce_display_overlay_id_t overlay);

/**
 * @brief Closes the drawing session opened by display__overlay_begin().
 *
 * If the overlay is currently shown, repaints its rect.
 *
 * @param overlay Overlay whose drawing session to close.
 */
bruce_result_t display__overlay_end(bruce_display_overlay_id_t overlay);

#ifdef __cplusplus
}
#endif
