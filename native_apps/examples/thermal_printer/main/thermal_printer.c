/* Thermal printer: drive a serial ESC/POS thermal printer (tested target: the
 * GOOJPRT / JP-QR701 58mm module, 384 dots per line, TTL serial, 9600 8N1
 * by default) over the unified core UART service (core_sdk/uart.h).
 *
 * Modes:
 *   - Print a text file (.txt/.log/.md/...): streamed straight to the printer.
 *   - Print an image (.jpg/.png/...): scaled to the paper width, converted to
 *     1bpp with Floyd-Steinberg dithering, sent as GS v 0 raster bands.
 *   - Live keyboard: keys you type are echoed on screen and sent to the printer
 *     as you go (the printer commits each line on newline).
 *   - Network printer: a raw TCP :9100 (JetDirect/"raw") listener that forwards
 *     whatever a PC sends straight to the printer, so a host "Generic / Text
 *     Only" or raw-9100 queue can print to it over Wi-Fi.
 *   - Test page / Settings.
 *
 * The app does not configure pins or baud itself: it attaches to an existing
 * UART line the core reports via uart__list() -- a board UART header, or a
 * "uart" peripheral the user adds under Settings > External Modules. Pick the
 * line once in Settings; its pins and baud come from whoever declared it.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/appdata.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/image.h"
#include "core_sdk/input.h"
#include "core_sdk/memory.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/storage.h"
#include "core_sdk/tcp.h"
#include "core_sdk/uart.h"
#include "core_sdk/wifi.h"

#define PRINTER_CONFIG_VERSION 2
#define PRINTER_NET_PORT 9100
#define PRINTER_MAX_WIDTH 832 /* Generous cap (wide 80mm heads are 576/640). */
#define PRINTER_BAND_ROWS 64  /* Raster rows per GS v 0 command. */
#define PRINTER_MAX_IMAGE_ROWS 4096

/* Dithering modes offered in the image preview. */
typedef enum {
    DITHER_FLOYD = 0, /* Floyd-Steinberg error diffusion (best for photos). */
    DITHER_ATKINSON,  /* Atkinson diffusion (lighter, crisper). */
    DITHER_ORDERED,   /* 4x4 Bayer ordered threshold (fast, patterned). */
    DITHER_THRESHOLD, /* Hard 50% threshold (line art). */
    DITHER_COUNT,
} dither_mode_t;

/* Horizontal placement when the image is narrower than the paper. */
typedef enum { ALIGN_LEFT = 0, ALIGN_CENTER, ALIGN_RIGHT, ALIGN_COUNT } align_mode_t;

/* Persisted settings. Kept tiny and versioned so a layout change resets cleanly.
 * The printer is reached through an existing UART line (a board header or an
 * External Modules "uart" peripheral), picked by name -- the app never touches
 * pins or baud itself; those belong to whoever declared the line. */
typedef struct {
    uint16_t version;
    char uart[BRUCE_UART_NAME_MAX]; /* Selected UART line name; empty = none chosen yet. */
    uint16_t width;                 /* Printer head width in dots (384 for 58mm). */
    uint8_t feed;                   /* Blank lines fed after a job. */
    uint8_t dither;                 /* Default dither_mode_t for images. */
    int8_t contrast;                /* Default contrast, -8..+8. */
    int8_t brightness;              /* Default brightness, -8..+8 (negative = darker/more ink). */
} printer_config_t;

static printer_config_t s_config;

/* Fullscreen menus with the title header, so the app fills the screen instead of
 * floating as a popup. */
static const bruce_dialog_options_t MENU_OPTIONS = {
    .style = BRUCE_DIALOG_STYLE_FULLSCREEN,
    .layout = BRUCE_DIALOG_LAYOUT_LIST,
};

/* -------------------------------------------------------------------------- */
/* Config                                                                     */
/* -------------------------------------------------------------------------- */

static void config_defaults(printer_config_t *config) {
    config->version = PRINTER_CONFIG_VERSION;
    config->uart[0] = '\0';
    config->width = 384;
    config->feed = 4;
    config->dither = DITHER_FLOYD;
    config->contrast = 1;    /* a touch of contrast and a darker bias counter the */
    config->brightness = -2; /* way thermal dots print lighter than the dither ratio */
}

static void config_load(void) {
    size_t got = 0;
    if (appdata__read("config", &s_config, sizeof(s_config), &got) != BRUCE_OK || got != sizeof(s_config) ||
        s_config.version != PRINTER_CONFIG_VERSION) {
        config_defaults(&s_config);
    }
    if (s_config.width == 0 || s_config.width > PRINTER_MAX_WIDTH) s_config.width = 384;
    s_config.uart[sizeof(s_config.uart) - 1] = '\0';
}

static void config_save(void) { (void)appdata__write("config", &s_config, sizeof(s_config)); }

/* -------------------------------------------------------------------------- */
/* Printer link                                                               */
/* -------------------------------------------------------------------------- */

static bruce_result_t printer_open(bruce_uart_id_t *out_uart) {
    return uart__open_device(s_config.uart, 256, out_uart);
}

/* Writes every byte, looping over partial writes. */
static bruce_result_t printer_write(bruce_uart_id_t uart, const void *data, size_t size) {
    const uint8_t *bytes = (const uint8_t *)data;
    size_t sent = 0;
    while (sent < size) {
        size_t wrote = 0;
        bruce_result_t result = uart__write(uart, bytes + sent, size - sent, &wrote);
        if (result != BRUCE_OK) return result;
        if (wrote == 0) return BRUCE_ERR_IO;
        sent += wrote;
    }
    return BRUCE_OK;
}

static void printer_init(bruce_uart_id_t uart) {
    (void)printer_write(uart, "\x1b\x40", 2); /* ESC @ : reset to defaults. */
    /* ESC @ resets the head/motor; data sent before that settles is dropped
     * (which is why a one-shot job prints nothing while live typing works). */
    runtime__delay(200);
}

static void printer_feed(bruce_uart_id_t uart, uint8_t lines) {
    uint8_t cmd[3] = {0x1b, 0x64, lines}; /* ESC d n : feed n lines. */
    (void)printer_write(uart, cmd, sizeof(cmd));
}

static bool back_pressed(void);

/* Sends text one line at a time, waiting for each line to leave the UART and
 * giving the head time to print it. The QR701 has a small receive buffer and no
 * flow control, so a bulk blast at 9600 overruns it (the head prints slower than
 * bytes arrive) and the tail is dropped -- which is why a one-shot job printed
 * only its first lines while live typing, naturally trickled in, worked. */
static bruce_result_t printer_print_text(bruce_uart_id_t uart, const char *data, size_t size) {
    size_t start = 0;
    for (size_t i = 0; i < size; ++i) {
        if (data[i] != '\n' && i + 1 != size) continue;
        size_t end = i + 1;
        if (printer_write(uart, data + start, end - start) != BRUCE_OK) return BRUCE_ERR_IO;
        (void)uart__drain(uart, 2000); /* let the line's bytes physically leave first */
        runtime__delay(60);            /* then let the head catch up before the next line */
        start = end;
        if (back_pressed()) return BRUCE_ERR_CANCELLED;
    }
    return BRUCE_OK;
}

/* Waits for queued bytes to actually leave the controller, then closes. Writes
 * only queue into the driver's TX buffer, so closing without draining first
 * would tear the UART down mid-transmission and drop the tail of the job. */
static void printer_finish(bruce_uart_id_t uart) {
    (void)uart__drain(uart, 5000);
    uart__close(uart);
}

/* True once a UART line has been chosen in Settings. */
static bool printer_configured(void) {
    if (s_config.uart[0] != '\0') return true;
    dialog__message(
        BRUCE_DIALOG_WARNING,
        "Printer",
        "Pick a UART line in Settings first. Add one under Settings > External Modules (a \"uart\" "
        "peripheral) if the list is empty."
    );
    return false;
}

/* True if BACK was pressed, so long jobs can bail out. */
static bool back_pressed(void) {
    bruce_input_event_t event;
    while (input__poll(&event) == BRUCE_OK) {
        if (event.action == BRUCE_INPUT_PRESS && event.code == BRUCE_INPUT_CODE_BACK) return true;
    }
    return false;
}

/* -------------------------------------------------------------------------- */
/* Text printing                                                              */
/* -------------------------------------------------------------------------- */

static void print_text_file(void) {
    if (!printer_configured()) return;

    char path[BRUCE_STORAGE_PATH_MAX];
    if (dialog__pick_file("/", ".txt,.log,.md,.csv,.json,.ini,.cfg", path, sizeof(path), "Text file") !=
        BRUCE_OK) {
        return;
    }

    bruce_file_id_t file;
    if (storage__open(path, BRUCE_STORAGE_OPEN_READ, &file) != BRUCE_OK) {
        dialog__message(BRUCE_DIALOG_ERROR, "Printer", "Could not open the file.");
        return;
    }

    bruce_uart_id_t uart;
    if (printer_open(&uart) != BRUCE_OK) {
        storage__close(file);
        dialog__message(
            BRUCE_DIALOG_ERROR, "Printer", "Could not open the UART line. Pick it again in Settings."
        );
        return;
    }

    dialog__message_show(BRUCE_DIALOG_INFO, "Printer", "Printing text... (Back to stop)");
    printer_init(uart);

    uint8_t buffer[512];
    bool ok = true;
    bool stopped = false;
    for (;;) {
        size_t got = 0;
        if (storage__read(file, buffer, sizeof(buffer), &got) != BRUCE_OK) {
            ok = false;
            break;
        }
        if (got == 0) break;
        bruce_result_t wrote = printer_print_text(uart, (const char *)buffer, got);
        if (wrote == BRUCE_ERR_CANCELLED) {
            stopped = true;
            break;
        }
        if (wrote != BRUCE_OK) {
            ok = false;
            break;
        }
    }
    if (ok && !stopped) printer_feed(uart, s_config.feed);

    printer_finish(uart);
    storage__close(file);

    if (stopped) dialog__message(BRUCE_DIALOG_WARNING, "Printer", "Stopped.");
    else if (ok) dialog__message(BRUCE_DIALOG_SUCCESS, "Printer", "Done.");
    else dialog__message(BRUCE_DIALOG_ERROR, "Printer", "Printing failed.");
}

/* -------------------------------------------------------------------------- */
/* Image printing                                                             */
/* -------------------------------------------------------------------------- */

/* ITU-R 601 luma from an RGB565 pixel, 0 (black) .. 255 (white). */
static int pixel_luma(uint16_t px) {
    int r = ((px >> 11) & 0x1f);
    int g = ((px >> 5) & 0x3f);
    int b = (px & 0x1f);
    r = (r << 3) | (r >> 2);
    g = (g << 2) | (g >> 4);
    b = (b << 3) | (b >> 2);
    return (r * 77 + g * 150 + b * 29) >> 8;
}

/* Per-image adjustments chosen in the preview. */
typedef struct {
    int scale;      /* image width as a percentage of the paper, 10..100 */
    int align;      /* align_mode_t */
    int dither;     /* dither_mode_t */
    int contrast;   /* -8..+8 */
    int brightness; /* -8..+8, negative = darker / more ink */
} image_settings_t;

/* Applies contrast (pivot 128) and brightness, clamped to 0..255. */
static int tone_map(int luma, int contrast, int brightness) {
    int value = ((luma - 128) * (contrast + 8)) / 8 + 128 + brightness * 12;
    return value < 0 ? 0 : value > 255 ? 255 : value;
}

/* A 1bpp page: one bit per dot, MSB first, each row byte-aligned. Set = burn. */
typedef struct {
    int width;
    int height;
    int stride;
    uint8_t *bits;
    bool external;
} mono_page_t;

static void mono_free(mono_page_t *page) {
    if (page->bits == NULL) return;
    if (page->external) memory__external_free(page->bits);
    else free(page->bits);
    page->bits = NULL;
}

/* 4x4 Bayer matrix (0..15) for ordered dithering. */
static const uint8_t BAYER4[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};

/* Renders `bitmap` to a 1bpp page applying the tone and dither settings.
 * Allocates page->bits (external/PSRAM when large). Returns false on OOM. */
static bool mono_render(const image_bitmap_t *bitmap, const image_settings_t *set, mono_page_t *out) {
    *out = (mono_page_t){0};
    int width = bitmap->width;
    int height = bitmap->height;
    if (width <= 0 || height <= 0) return false;
    if (height > PRINTER_MAX_IMAGE_ROWS) height = PRINTER_MAX_IMAGE_ROWS;
    int stride = (width + 7) / 8;
    size_t bytes = (size_t)stride * height;

    uint8_t *bits = NULL;
    bool external = false;
    if (bytes > 8192) {
        bits = (uint8_t *)memory__external_malloc_writable(bytes);
        external = bits != NULL;
    }
    if (bits == NULL) bits = (uint8_t *)malloc(bytes);
    if (bits == NULL) return false;
    memset(bits, 0, bytes);
    *out =
        (mono_page_t){.width = width, .height = height, .stride = stride, .bits = bits, .external = external};

    bool diffuse = set->dither == DITHER_FLOYD || set->dither == DITHER_ATKINSON;
    int16_t *err_cur = NULL;
    int16_t *err_next = NULL;
    if (diffuse) {
        err_cur = (int16_t *)calloc((size_t)width + 4, sizeof(int16_t));
        err_next = (int16_t *)calloc((size_t)width + 4, sizeof(int16_t));
        if (err_cur == NULL || err_next == NULL) {
            free(err_cur);
            free(err_next);
            mono_free(out);
            return false;
        }
    }

    for (int y = 0; y < height; ++y) {
        const uint16_t *src = bitmap->pixels + (size_t)y * bitmap->width;
        uint8_t *row = bits + (size_t)y * stride;
        if (diffuse) memset(err_next, 0, ((size_t)width + 4) * sizeof(int16_t));
        for (int x = 0; x < width; ++x) {
            int luma = tone_map(pixel_luma(src[x]), set->contrast, set->brightness);
            bool black;
            if (set->dither == DITHER_THRESHOLD) {
                black = luma < 128;
            } else if (set->dither == DITHER_ORDERED) {
                black = luma < (BAYER4[(y & 3) * 4 + (x & 3)] * 255) / 15;
            } else {
                int value = luma + err_cur[x + 2]; /* index base +2 so x-1 is valid */
                int output = value < 128 ? 0 : 255;
                black = output == 0;
                int error = value - output;
                if (set->dither == DITHER_ATKINSON) {
                    int e = error / 8; /* crisp, slightly lighter than Floyd */
                    err_cur[x + 3] += (int16_t)e;
                    err_cur[x + 4] += (int16_t)e;
                    err_next[x + 1] += (int16_t)e;
                    err_next[x + 2] += (int16_t)e;
                    err_next[x + 3] += (int16_t)e;
                } else { /* Floyd-Steinberg: 7 right, 3 below-left, 5 below, 1 below-right */
                    err_cur[x + 3] += (int16_t)(error * 7 / 16);
                    err_next[x + 1] += (int16_t)(error * 3 / 16);
                    err_next[x + 2] += (int16_t)(error * 5 / 16);
                    err_next[x + 3] += (int16_t)(error * 1 / 16);
                }
            }
            if (black) row[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
        }
        if (diffuse) {
            int16_t *swap = err_cur;
            err_cur = err_next;
            err_next = swap;
        }
    }
    free(err_cur);
    free(err_next);
    return true;
}

/* Sends a 1bpp page as GS v 0 raster bands, placed within the paper width by
 * `align`. Paced per band for the no-flow-control printer. */
static bruce_result_t
mono_send(bruce_uart_id_t uart, const mono_page_t *page, int paper_width, int align, bool *out_stopped) {
    int img_w = page->width < paper_width ? page->width : paper_width;
    int x_off = align == ALIGN_CENTER  ? (paper_width - img_w) / 2
                : align == ALIGN_RIGHT ? (paper_width - img_w)
                                       : 0;
    int paper_stride = (paper_width + 7) / 8;
    uint8_t *band = (uint8_t *)malloc((size_t)paper_stride * PRINTER_BAND_ROWS);
    if (band == NULL) return BRUCE_ERR_NO_MEMORY;

    bruce_result_t result = BRUCE_OK;
    int y = 0;
    while (y < page->height && result == BRUCE_OK) {
        int rows = page->height - y;
        if (rows > PRINTER_BAND_ROWS) rows = PRINTER_BAND_ROWS;
        memset(band, 0, (size_t)paper_stride * rows);
        for (int row = 0; row < rows; ++row) {
            const uint8_t *src = page->bits + (size_t)(y + row) * page->stride;
            uint8_t *dst = band + (size_t)row * paper_stride;
            for (int x = 0; x < img_w; ++x) {
                if (src[x >> 3] & (0x80 >> (x & 7))) {
                    int px = x + x_off;
                    dst[px >> 3] |= (uint8_t)(0x80 >> (px & 7));
                }
            }
        }
        uint8_t header[8] = {
            0x1d,
            0x76,
            0x30,
            0x00, /* GS v 0 m=0 */
            (uint8_t)(paper_stride & 0xff),
            (uint8_t)((paper_stride >> 8) & 0xff),
            (uint8_t)(rows & 0xff),
            (uint8_t)((rows >> 8) & 0xff),
        };
        result = printer_write(uart, header, sizeof(header));
        if (result == BRUCE_OK) result = printer_write(uart, band, (size_t)paper_stride * rows);
        if (result != BRUCE_OK) break;
        (void)uart__drain(uart, 4000);
        runtime__delay((uint32_t)rows); /* let the head burn the band */
        if (back_pressed()) {
            *out_stopped = true;
            break;
        }
        y += rows;
    }
    free(band);
    return result;
}

/* Makes `scaled` the source shrunk to the paper width at `scale` percent, or
 * leaves *have false to mean "use the source as-is". Only ever shrinks: the
 * resizer cannot upscale, and copying an already-small image just wastes PSRAM
 * (and can fail on tight boards). Releases a previous result first. */
static void preview_rescale(const image_bitmap_t *source, int scale, image_bitmap_t *scaled, bool *have) {
    if (*have) {
        image__bitmap_release(scaled);
        *have = false;
    }
    int target = s_config.width * scale / 100;
    if (target < 16) target = 16;
    if (target > s_config.width) target = s_config.width;
    if (source->width <= (uint16_t)target) return; /* already fits: print at native width */
    if (image__bitmap_resize(source, (uint16_t)target, PRINTER_MAX_IMAGE_ROWS, scaled) == BRUCE_OK)
        *have = true; /* on failure, fall back to the full-size source */
}

/* Footer entries, in navigation order. The first five are adjustable values;
 * the last three are buttons. */
enum {
    PREVIEW_ITEM_SCALE = 0,
    PREVIEW_ITEM_ALIGN,
    PREVIEW_ITEM_DITHER,
    PREVIEW_ITEM_CONTRAST,
    PREVIEW_ITEM_BRIGHT,
    PREVIEW_ITEM_PREVIEW,
    PREVIEW_ITEM_OK,
    PREVIEW_ITEM_BACK,
    PREVIEW_ITEM_COUNT,
};

static const char *dither_short(int dither) {
    switch (dither) {
        case DITHER_FLOYD: return "FS";
        case DITHER_ATKINSON: return "Atk";
        case DITHER_ORDERED: return "Ord";
        default: return "Thr";
    }
}

/* Draws one footer entry and returns the x for the next. Focused entries show
 * yellow; a value that is open for adjusting shows green. */
static int draw_item(int x, int y, int cwpx, const char *text, bool focused, bool editing) {
    display__set_text_color(editing ? BRUCE_COLOR_GREEN : focused ? BRUCE_COLOR_YELLOW : BRUCE_COLOR_WHITE);
    display__draw_string(text, (int16_t)x, (int16_t)y);
    return x + (int)(strlen(text) + 1) * cwpx;
}

/* Draws the editor: the image (fit, or a 1:1 crop when zoomed) above a compact,
 * auto-wrapped row of entries. Returns the image area size via out_aw/out_ah so
 * the caller can clamp the zoom scroll to it. */
static void preview_draw(
    const mono_page_t *page, const image_settings_t *set, int field, bool editing, bool zoomed, int ox,
    int oy, int *out_aw, int *out_ah
) {
    int w = display__width();
    int h = display__height();
    int16_t cw = 6, ch = 8;
    display__get_font_metrics(&cw, &ch);
    int scale = display__ui_scale();
    if (scale < 1) scale = 1;
    int cwpx = cw * scale;
    int line_h = ch * scale + 2;

    /* Short labels, so they pack onto as few lines as the width allows. */
    char txt[PREVIEW_ITEM_COUNT][16];
    const char *align_s = set->align == ALIGN_LEFT ? "L" : set->align == ALIGN_RIGHT ? "R" : "C";
    snprintf(txt[PREVIEW_ITEM_SCALE], 16, "Scl %d%%", set->scale);
    snprintf(txt[PREVIEW_ITEM_ALIGN], 16, "Aln %s", align_s);
    snprintf(txt[PREVIEW_ITEM_DITHER], 16, "Dth %s", dither_short(set->dither));
    snprintf(txt[PREVIEW_ITEM_CONTRAST], 16, "Con %+d", set->contrast);
    snprintf(txt[PREVIEW_ITEM_BRIGHT], 16, "Bri %+d", set->brightness);
    snprintf(txt[PREVIEW_ITEM_PREVIEW], 16, "Preview");
    snprintf(txt[PREVIEW_ITEM_OK], 16, "OK");
    snprintf(txt[PREVIEW_ITEM_BACK], 16, "Back");

    int line_of[PREVIEW_ITEM_COUNT];
    int lines = 1;
    int x = 2;
    for (int i = 0; i < PREVIEW_ITEM_COUNT; ++i) {
        int iw = (int)(strlen(txt[i]) + 1) * cwpx;
        if (x > 2 && x + iw > w) {
            ++lines;
            x = 2;
        }
        line_of[i] = lines - 1;
        x += iw;
    }
    int footer_h = lines * line_h + 2;
    int footer_top = h - footer_h;

    int area_x = 4, area_y = 2;
    int area_w = w - 8;
    int area_h = footer_top - area_y - 2;
    if (area_h < 8) area_h = 8;
    *out_aw = area_w;
    *out_ah = area_h;

    display__begin_frame();
    display__fill_screen(BRUCE_COLOR_BLACK);
    display__set_text_bg_color(BRUCE_COLOR_BLACK);
    display__set_text_size((float)scale);

    if (zoomed) {
        /* One print dot per screen pixel, scrolled by (ox, oy). */
        int view_stride = (area_w + 7) / 8;
        uint8_t *view = (uint8_t *)malloc((size_t)view_stride * area_h);
        int vw = page->width - ox;
        if (vw > area_w) vw = area_w;
        if (vw < 0) vw = 0;
        int vh = page->height - oy;
        if (vh > area_h) vh = area_h;
        if (vh < 0) vh = 0;
        display__fill_rect(
            (int16_t)area_x, (int16_t)area_y, (int16_t)area_w, (int16_t)area_h, BRUCE_COLOR_WHITE
        );
        display__set_text_bg_color(BRUCE_COLOR_WHITE);
        if (view != NULL) {
            memset(view, 0, (size_t)view_stride * area_h);
            for (int r = 0; r < vh; ++r) {
                const uint8_t *s = page->bits + (size_t)(oy + r) * page->stride;
                uint8_t *d = view + (size_t)r * view_stride;
                for (int c = 0; c < vw; ++c) {
                    int sx = ox + c;
                    if (s[sx >> 3] & (0x80 >> (sx & 7))) d[c >> 3] |= (uint8_t)(0x80 >> (c & 7));
                }
            }
            display__draw_bitmap(
                (int16_t)area_x, (int16_t)area_y, view, (int16_t)area_w, (int16_t)area_h, BRUCE_COLOR_BLACK
            );
            free(view);
        }
    } else {
        /* Fit the whole image into the area, on white paper. */
        int pw = page->width > 0 ? page->width : 1;
        int ph = page->height > 0 ? page->height : 1;
        int dw = area_w;
        int dh = (int)((long)area_w * ph / pw);
        if (dh > area_h) {
            dh = area_h;
            dw = (int)((long)area_h * pw / ph);
        }
        int ix = area_x + (area_w - dw) / 2;
        int iy = area_y + (area_h - dh) / 2;
        display__fill_rect((int16_t)ix, (int16_t)iy, (int16_t)dw, (int16_t)dh, BRUCE_COLOR_WHITE);
        display__set_text_bg_color(BRUCE_COLOR_WHITE);
        display__draw_bitmap_scaled(
            (int16_t)ix,
            (int16_t)iy,
            page->bits,
            (int16_t)page->width,
            (int16_t)page->height,
            (int16_t)dw,
            (int16_t)dh,
            BRUCE_COLOR_BLACK
        );
    }

    display__set_text_bg_color(BRUCE_COLOR_BLACK);
    int curline = -1;
    x = 2;
    for (int i = 0; i < PREVIEW_ITEM_COUNT; ++i) {
        if (line_of[i] != curline) {
            curline = line_of[i];
            x = 2;
        }
        bool focused = field == i;
        bool green = i == PREVIEW_ITEM_PREVIEW ? zoomed : editing && focused;
        x = draw_item(x, footer_top + curline * line_h, cwpx, txt[i], focused, green);
    }
    display__present();
}

/* Adjusts the active field by `delta`. Sets *rescale when the geometry (scale)
 * changed and *rerender when the pixels need re-dithering. */
static void preview_adjust(image_settings_t *set, int field, int delta, bool *rescale, bool *rerender) {
    switch (field) {
        case 0:
            set->scale += delta * 5;
            if (set->scale < 10) set->scale = 10;
            if (set->scale > 100) set->scale = 100;
            *rescale = true;
            break;
        case 1: set->align = (set->align + delta + ALIGN_COUNT) % ALIGN_COUNT; break;
        case 2:
            set->dither = (set->dither + delta + DITHER_COUNT) % DITHER_COUNT;
            *rerender = true;
            break;
        case 3:
            set->contrast += delta;
            if (set->contrast < -8) set->contrast = -8;
            if (set->contrast > 8) set->contrast = 8;
            *rerender = true;
            break;
        case 4:
            set->brightness += delta;
            if (set->brightness < -8) set->brightness = -8;
            if (set->brightness > 8) set->brightness = 8;
            *rerender = true;
            break;
        default: break;
    }
}

/* Interactive preview. On OK, transfers the rendered page to *out_page (caller
 * frees it) and returns true. On Back, frees everything and returns false. */
static bool image_preview(const image_bitmap_t *source, image_settings_t *set, mono_page_t *out_page) {
    image_bitmap_t scaled;
    bool have_scaled = false;
    mono_page_t page = {0};
    int field = 0;
    bool editing = false;
    bool zoomed = false;    /* 1:1 view toggled by the Preview button; persists */
    bool scrolling = false; /* nav keys pan the zoomed image instead of moving focus */
    int ox = 0, oy = 0;
    int area_w = 8, area_h = 8;
    bool rescale = true;
    bool rerender = true;
    bool ok = false;

    for (;;) {
        if (rescale) {
            preview_rescale(source, set->scale, &scaled, &have_scaled);
            rescale = false;
            rerender = true;
            ox = oy = 0;
        }
        if (rerender) {
            mono_free(&page);
            const image_bitmap_t *src = have_scaled ? &scaled : source;
            if (!mono_render(src, set, &page)) {
                dialog__message(BRUCE_DIALOG_ERROR, "Printer", "Out of memory for this image.");
                break;
            }
            rerender = false;
        }
        preview_draw(&page, set, field, editing, zoomed, ox, oy, &area_w, &area_h);

        bruce_input_event_t event;
        if (input__read(&event, 2000) != BRUCE_OK) continue;
        if (event.action != BRUCE_INPUT_PRESS) continue;
        int32_t code = event.code;
        bool prev =
            code == BRUCE_INPUT_CODE_UP || code == BRUCE_INPUT_CODE_LEFT || code == BRUCE_INPUT_CODE_PREV;
        bool next =
            code == BRUCE_INPUT_CODE_DOWN || code == BRUCE_INPUT_CODE_RIGHT || code == BRUCE_INPUT_CODE_NEXT;

        if (editing) {
            /* A value is open: nav keys change it, OK/Back close it. */
            if (prev) preview_adjust(set, field, -1, &rescale, &rerender);
            else if (next) preview_adjust(set, field, +1, &rescale, &rerender);
            else if (code == BRUCE_INPUT_CODE_SELECT || code == BRUCE_INPUT_CODE_BACK) editing = false;
            continue;
        }

        if (scrolling) {
            /* Panning the 1:1 image a whole screen at a time. OK/Back stop panning
             * but keep the zoom (the image stays zoomed in). */
            int max_ox = page.width > area_w ? page.width - area_w : 0;
            int max_oy = page.height > area_h ? page.height - area_h : 0;
            if (code == BRUCE_INPUT_CODE_LEFT) ox -= area_w;
            else if (code == BRUCE_INPUT_CODE_RIGHT) ox += area_w;
            else if (code == BRUCE_INPUT_CODE_UP || code == BRUCE_INPUT_CODE_PREV) oy -= area_h;
            else if (code == BRUCE_INPUT_CODE_DOWN || code == BRUCE_INPUT_CODE_NEXT) oy += area_h;
            else if (code == BRUCE_INPUT_CODE_SELECT || code == BRUCE_INPUT_CODE_BACK) scrolling = false;
            if (ox < 0) ox = 0;
            if (ox > max_ox) ox = max_ox;
            if (oy < 0) oy = 0;
            if (oy > max_oy) oy = max_oy;
            continue;
        }

        /* Moving between entries. */
        if (code == BRUCE_INPUT_CODE_BACK) break; /* same as the Back button */
        if (prev) field = (field + PREVIEW_ITEM_COUNT - 1) % PREVIEW_ITEM_COUNT;
        else if (next) field = (field + 1) % PREVIEW_ITEM_COUNT;
        else if (code == BRUCE_INPUT_CODE_SELECT) {
            if (field <= PREVIEW_ITEM_BRIGHT) editing = true; /* open the value for adjusting */
            else if (field == PREVIEW_ITEM_PREVIEW) {
                zoomed = !zoomed; /* toggle: a press zooms in, the next zooms out */
                if (zoomed) {
                    scrolling = true;
                    ox = oy = 0;
                }
            } else if (field == PREVIEW_ITEM_OK) {
                ok = true;
                break;
            } else break; /* PREVIEW_ITEM_BACK */
        }
    }

    if (have_scaled) image__bitmap_release(&scaled);
    if (ok) {
        *out_page = page; /* ownership passes to the caller */
    } else {
        mono_free(&page);
    }
    return ok;
}

static void print_image_file(void) {
    if (!printer_configured()) return;

    char path[BRUCE_STORAGE_PATH_MAX];
    if (dialog__pick_file("/", ".jpg,.jpeg,.png,.bmp,.gif", path, sizeof(path), "Image") != BRUCE_OK) {
        return;
    }

    image_bitmap_t source;
    if (image__get_bitmap_from_file(path, NULL, &source) != BRUCE_OK) {
        dialog__message(BRUCE_DIALOG_ERROR, "Printer", "Could not load the image.");
        return;
    }

    image_settings_t set = {
        .scale = 100,
        .align = ALIGN_CENTER,
        .dither = s_config.dither,
        .contrast = s_config.contrast,
        .brightness = s_config.brightness,
    };
    mono_page_t page = {0};
    bool go = image_preview(&source, &set, &page);
    image__bitmap_release(&source);
    if (!go) return;

    /* Remember the tonal choices as the new defaults. */
    s_config.dither = (uint8_t)set.dither;
    s_config.contrast = (int8_t)set.contrast;
    s_config.brightness = (int8_t)set.brightness;
    config_save();

    bruce_uart_id_t uart;
    if (printer_open(&uart) != BRUCE_OK) {
        mono_free(&page);
        dialog__message(
            BRUCE_DIALOG_ERROR, "Printer", "Could not open the UART line. Pick it again in Settings."
        );
        return;
    }

    dialog__message_show(BRUCE_DIALOG_INFO, "Printer", "Printing image... (Back to stop)");
    printer_init(uart);
    bool stopped = false;
    bruce_result_t result = mono_send(uart, &page, s_config.width, set.align, &stopped);
    if (result == BRUCE_OK && !stopped) printer_feed(uart, s_config.feed);

    printer_finish(uart);
    mono_free(&page);

    if (stopped) dialog__message(BRUCE_DIALOG_WARNING, "Printer", "Stopped.");
    else if (result == BRUCE_OK) dialog__message(BRUCE_DIALOG_SUCCESS, "Printer", "Done.");
    else if (result == BRUCE_ERR_NO_MEMORY)
        dialog__message(BRUCE_DIALOG_ERROR, "Printer", "Out of memory for this image.");
    else dialog__message(BRUCE_DIALOG_ERROR, "Printer", "Printing failed.");
}

/* -------------------------------------------------------------------------- */
/* Live keyboard                                                              */
/* -------------------------------------------------------------------------- */

#define LIVE_BUFFER 1024

/* Redraws the on-screen echo: a header and the tail of what has been typed,
 * wrapped to the viewport. */
static void live_draw(const char *text, size_t len) {
    int w = display__width();
    int h = display__height();
    int16_t cw = 6, ch = 8;
    display__get_font_metrics(&cw, &ch);
    int scale = display__ui_scale();
    if (scale < 1) scale = 1;
    int line_h = ch * scale + 2;
    int cols = cw > 0 ? w / (cw * scale) : 32;
    if (cols < 1) cols = 1;

    display__begin_frame();
    display__fill_screen(BRUCE_COLOR_BLACK); /* own dark background, not the (light) theme fill */
    display__set_text_bg_color(BRUCE_COLOR_BLACK);
    display__set_text_size((float)scale);
    display__set_text_color(BRUCE_COLOR_CYAN);
    display__draw_string("LIVE  -  type to print, Back to exit", 2, 2);
    display__set_text_color(BRUCE_COLOR_WHITE);

    int top = line_h + 4;
    int rows = (h - top) / line_h;
    if (rows < 1) rows = 1;

    /* Walk the text into wrapped rows, keep the last `rows`. */
    int total = 0;
    int col = 0;
    for (size_t i = 0; i < len; ++i) {
        if (text[i] == '\n') {
            total++;
            col = 0;
        } else if (++col >= cols) {
            total++;
            col = 0;
        }
    }
    total++; /* the row in progress */

    int skip = total - rows;
    if (skip < 0) skip = 0;

    int cur_row = 0;
    int draw_row = 0;
    int x = 2;
    col = 0;
    for (size_t i = 0; i <= len; ++i) {
        bool newline = (i == len) ? false : (text[i] == '\n');
        bool wrap = (i < len) && !newline && col >= cols;
        if (i < len && !newline && !wrap) {
            if (cur_row >= skip) {
                char ch1[2] = {text[i], 0};
                display__draw_string(
                    ch1, (int16_t)(x + col * cw * scale), (int16_t)(top + draw_row * line_h)
                );
            }
            col++;
            continue;
        }
        if (wrap) {
            if (cur_row >= skip) draw_row++;
            cur_row++;
            col = 0;
            /* re-handle this character on the new row */
            if (i < len && !newline) {
                if (cur_row >= skip) {
                    char ch1[2] = {text[i], 0};
                    display__draw_string(
                        ch1, (int16_t)(x + col * cw * scale), (int16_t)(top + draw_row * line_h)
                    );
                }
                col++;
            }
            continue;
        }
        if (newline) {
            if (cur_row >= skip) draw_row++;
            cur_row++;
            col = 0;
        }
    }

    display__present();
}

static void live_keyboard(void) {
    if (!printer_configured()) return;

    bruce_uart_id_t uart;
    if (printer_open(&uart) != BRUCE_OK) {
        dialog__message(
            BRUCE_DIALOG_ERROR, "Printer", "Could not open the UART line. Pick it again in Settings."
        );
        return;
    }
    printer_init(uart);

    char text[LIVE_BUFFER];
    size_t len = 0;
    live_draw(text, len);

    for (;;) {
        bruce_input_event_t event;
        if (input__read(&event, 200) != BRUCE_OK) continue;
        if (event.action != BRUCE_INPUT_PRESS) continue;
        if (event.code == BRUCE_INPUT_CODE_BACK) break;
        if (event.type != BRUCE_INPUT_KEY) continue;

        int code = event.code;
        bool typed = event.value == event.code;
        char out = 0;
        if (code == '\r' || code == '\n') {
            out = '\n';
        } else if ((code == 0x08 || code == BRUCE_INPUT_CODE_DELETE) && len > 0) {
            /* Backspace erases on screen only; a printed dot can't be recalled. */
            len--;
            live_draw(text, len);
            continue;
        } else if (typed && code >= 0x20 && code <= 0x7e) {
            out = (char)code;
        } else {
            continue;
        }

        if (printer_write(uart, &out, 1) != BRUCE_OK) {
            dialog__message(BRUCE_DIALOG_ERROR, "Printer", "Write failed.");
            break;
        }
        if (len < sizeof(text) - 1) {
            text[len++] = out;
        } else {
            memmove(text, text + 1, sizeof(text) - 2);
            text[sizeof(text) - 2] = out;
        }
        live_draw(text, len);
    }

    printer_feed(uart, s_config.feed);
    printer_finish(uart);
}

/* -------------------------------------------------------------------------- */
/* Network printer (raw TCP :9100)                                            */
/* -------------------------------------------------------------------------- */

static void net_draw(const char *line1, const char *line2) {
    display__begin_frame();
    display__fill_screen(BRUCE_COLOR_BLACK); /* own dark background, not the (light) theme fill */
    display__set_text_bg_color(BRUCE_COLOR_BLACK);
    display__set_text_size(1.0f);
    display__set_text_color(BRUCE_COLOR_CYAN);
    display__draw_string("NETWORK PRINTER", 2, 2);
    display__set_text_color(BRUCE_COLOR_WHITE);
    if (line1) display__draw_string(line1, 2, 24);
    if (line2) display__draw_string(line2, 2, 40);
    display__set_text_color(BRUCE_COLOR_DARKGREY);
    display__draw_string("Back to stop", 2, 64);
    display__present();
}

static void net_printer(void) {
    if (!printer_configured()) return;
    if (!wifi__is_connected()) {
        dialog__message(BRUCE_DIALOG_WARNING, "Printer", "Connect to Wi-Fi first.");
        return;
    }

    bruce_tcp_id_t listener;
    if (tcp__listen(PRINTER_NET_PORT, &listener) != BRUCE_OK) {
        dialog__message(BRUCE_DIALOG_ERROR, "Printer", "Could not listen on port 9100.");
        return;
    }

    bruce_uart_id_t uart;
    if (printer_open(&uart) != BRUCE_OK) {
        tcp__close(listener);
        dialog__message(
            BRUCE_DIALOG_ERROR, "Printer", "Could not open the UART line. Pick it again in Settings."
        );
        return;
    }
    printer_init(uart);

    const char *ip = wifi__get_ip();
    char banner[64];
    snprintf(banner, sizeof(banner), "%s : %d", (ip && *ip) ? ip : "?", PRINTER_NET_PORT);
    net_draw(banner, "Waiting for a host...");

    bool running = true;
    while (running) {
        if (back_pressed()) break;

        bruce_tcp_id_t client;
        bruce_tcp_endpoint_t peer;
        bruce_result_t accepted = tcp__accept(listener, 300, &client, &peer);
        if (accepted == BRUCE_ERR_TIMEOUT) continue;
        if (accepted != BRUCE_OK) break;

        char from[96];
        snprintf(from, sizeof(from), "From %s", peer.host);
        net_draw(banner, from);

        uint8_t buffer[512];
        for (;;) {
            if (back_pressed()) {
                running = false;
                break;
            }
            size_t got = 0;
            bruce_result_t read = tcp__read(client, buffer, sizeof(buffer), 500, &got);
            if (read == BRUCE_ERR_TIMEOUT) continue;
            if (read != BRUCE_OK || got == 0) break; /* peer closed */
            if (printer_write(uart, buffer, got) != BRUCE_OK) break;
        }
        tcp__close(client);
        printer_feed(uart, s_config.feed);
        net_draw(banner, "Waiting for a host...");
    }

    printer_finish(uart);
    tcp__close(listener);
}

/* -------------------------------------------------------------------------- */
/* Test page                                                                  */
/* -------------------------------------------------------------------------- */

static void test_page(void) {
    if (!printer_configured()) return;
    bruce_uart_id_t uart;
    if (printer_open(&uart) != BRUCE_OK) {
        dialog__message(
            BRUCE_DIALOG_ERROR, "Printer", "Could not open the UART line. Pick it again in Settings."
        );
        return;
    }
    printer_init(uart);
    char line[64];
    snprintf(
        line,
        sizeof(line),
        "BruceOS printer test\nUART %s  width %u dots\n",
        s_config.uart,
        (unsigned)s_config.width
    );
    (void)printer_print_text(uart, line, strlen(line));
    const char *sample = "ABCDEFGHIJKLMNOPQRSTUVWXYZ\n"
                         "abcdefghijklmnopqrstuvwxyz\n"
                         "0123456789 !@#$%^&*()-=+_\n";
    (void)printer_print_text(uart, sample, strlen(sample));
    printer_feed(uart, s_config.feed);
    printer_finish(uart);
    dialog__message(BRUCE_DIALOG_SUCCESS, "Printer", "Test page sent.");
}

/* -------------------------------------------------------------------------- */
/* Settings                                                                   */
/* -------------------------------------------------------------------------- */

#define PRINTER_MAX_UARTS 8

/* Lets the user pick one of the UART lines the core reports (board headers and
 * External Modules UARTs). Stores the chosen line's name. */
static void pick_uart(void) {
    bruce_uart_info_t lines[PRINTER_MAX_UARTS];
    size_t count = 0;
    uart__list(lines, PRINTER_MAX_UARTS, &count);
    if (count == 0) {
        dialog__message(
            BRUCE_DIALOG_WARNING,
            "No UART lines",
            "No UART is declared. Add a \"uart\" peripheral under Settings > External Modules, then "
            "come back here."
        );
        return;
    }
    if (count > PRINTER_MAX_UARTS) count = PRINTER_MAX_UARTS;

    char right[PRINTER_MAX_UARTS][36];
    bruce_dialog_choice_t choices[PRINTER_MAX_UARTS];
    for (size_t i = 0; i < count; ++i) {
        snprintf(
            right[i],
            sizeof(right[i]),
            "tx%d %lu%s%s",
            lines[i].tx,
            (unsigned long)lines[i].baud,
            lines[i].software ? " soft" : "",
            lines[i].open ? " busy" : ""
        );
        choices[i] = (bruce_dialog_choice_t){.label = lines[i].name, .right_text = right[i]};
    }
    size_t selected = 0;
    if (dialog__choice_ex("Pick a UART", NULL, choices, count, &selected, &MENU_OPTIONS) != BRUCE_OK) {
        return;
    }
    snprintf(s_config.uart, sizeof(s_config.uart), "%s", lines[selected].name);
    config_save();
}

static void settings_menu(void) {
    for (;;) {
        char uart_s[BRUCE_UART_NAME_MAX + 4];
        char width_s[24];
        char feed_s[24];
        snprintf(uart_s, sizeof(uart_s), "%s", s_config.uart[0] ? s_config.uart : "none");
        snprintf(width_s, sizeof(width_s), "%u dots", (unsigned)s_config.width);
        snprintf(feed_s, sizeof(feed_s), "%u lines", (unsigned)s_config.feed);

        bruce_dialog_choice_t choices[] = {
            {.label = "UART line", .right_text = uart_s},
            {.label = "Paper width", .right_text = width_s},
            {.label = "Feed after job", .right_text = feed_s},
            {.label = "Back"},
        };
        size_t selected = 0;
        if (dialog__choice_ex(
                "Printer settings",
                NULL,
                choices,
                sizeof(choices) / sizeof(choices[0]),
                &selected,
                &MENU_OPTIONS
            ) != BRUCE_OK) {
            return;
        }
        char buffer[16];
        char initial[16];
        switch (selected) {
            case 0: pick_uart(); break;
            case 1:
                snprintf(initial, sizeof(initial), "%u", (unsigned)s_config.width);
                if (dialog__number_input(
                        "Paper width", "Head width in dots (384 = 58mm)", initial, buffer, sizeof(buffer)
                    ) == BRUCE_OK) {
                    long value = strtol(buffer, NULL, 10);
                    if (value > 0 && value <= PRINTER_MAX_WIDTH) s_config.width = (uint16_t)value;
                    config_save();
                }
                break;
            case 2:
                snprintf(initial, sizeof(initial), "%u", (unsigned)s_config.feed);
                if (dialog__number_input(
                        "Feed after job", "Blank lines fed after printing", initial, buffer, sizeof(buffer)
                    ) == BRUCE_OK) {
                    long value = strtol(buffer, NULL, 10);
                    if (value >= 0 && value <= 20) s_config.feed = (uint8_t)value;
                    config_save();
                }
                break;
            default: return;
        }
    }
}

/* -------------------------------------------------------------------------- */
/* Main menu                                                                  */
/* -------------------------------------------------------------------------- */

int app_main(int argc, char *argv[]) {
    (void)argc;
    (void)argv;
    config_load();

    for (;;) {
        bruce_dialog_choice_t choices[] = {
            {.label = "Print text file", .icon_name = "file-document"},
            {.label = "Print image",     .icon_name = "file-image"   },
            {.label = "Live keyboard",   .icon_name = "keyboard"     },
            {.label = "Network printer", .icon_name = "wifi"         },
            {.label = "Test page",       .icon_name = "printer"      },
            {.label = "Settings",        .icon_name = "cog"          },
            {.label = "Exit",            .icon_name = "close"        },
        };
        size_t selected = 0;
        if (dialog__choice_ex(
                "Thermal printer",
                NULL,
                choices,
                sizeof(choices) / sizeof(choices[0]),
                &selected,
                &MENU_OPTIONS
            ) != BRUCE_OK) {
            break; /* Back on the top menu exits. */
        }
        switch (selected) {
            case 0: print_text_file(); break;
            case 1: print_image_file(); break;
            case 2: live_keyboard(); break;
            case 3: net_printer(); break;
            case 4: test_page(); break;
            case 5: settings_menu(); break;
            default: return 0;
        }
    }
    return 0;
}
