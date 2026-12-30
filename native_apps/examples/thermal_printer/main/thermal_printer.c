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
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/storage.h"
#include "core_sdk/tcp.h"
#include "core_sdk/uart.h"
#include "core_sdk/wifi.h"

#define PRINTER_CONFIG_VERSION 1
#define PRINTER_NET_PORT 9100
#define PRINTER_MAX_WIDTH 832 /* Generous cap (wide 80mm heads are 576/640). */
#define PRINTER_BAND_ROWS 64  /* Raster rows per GS v 0 command. */
#define PRINTER_MAX_IMAGE_ROWS 4096

/* Persisted settings. Kept tiny and versioned so a layout change resets cleanly.
 * The printer is reached through an existing UART line (a board header or an
 * External Modules "uart" peripheral), picked by name -- the app never touches
 * pins or baud itself; those belong to whoever declared the line. */
typedef struct {
    uint16_t version;
    char uart[BRUCE_UART_NAME_MAX]; /* Selected UART line name; empty = none chosen yet. */
    uint16_t width;                 /* Printer head width in dots (384 for 58mm). */
    uint8_t feed;                   /* Blank lines fed after a job. */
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

/* Floyd-Steinberg dither `bitmap` to 1bpp and send it as GS v 0 raster bands.
 * A set bit means "burn a dot" (dark pixel). Error is diffused row to row via
 * two running error rows. */
static bruce_result_t print_bitmap(bruce_uart_id_t uart, const image_bitmap_t *bitmap, bool *out_stopped) {
    int width = bitmap->width;
    int height = bitmap->height;
    if (width <= 0 || height <= 0) return BRUCE_ERR_INVALID_ARGUMENT;
    if (width > s_config.width) width = s_config.width;
    if (height > PRINTER_MAX_IMAGE_ROWS) height = PRINTER_MAX_IMAGE_ROWS;

    int bytes_per_row = (width + 7) / 8;
    int16_t *err_cur = (int16_t *)calloc((size_t)width + 2, sizeof(int16_t));
    int16_t *err_next = (int16_t *)calloc((size_t)width + 2, sizeof(int16_t));
    uint8_t *band = (uint8_t *)malloc((size_t)bytes_per_row * PRINTER_BAND_ROWS);
    if (err_cur == NULL || err_next == NULL || band == NULL) {
        free(err_cur);
        free(err_next);
        free(band);
        return BRUCE_ERR_NO_MEMORY;
    }

    bruce_result_t result = BRUCE_OK;
    int y = 0;
    while (y < height && result == BRUCE_OK) {
        int rows = height - y;
        if (rows > PRINTER_BAND_ROWS) rows = PRINTER_BAND_ROWS;
        memset(band, 0, (size_t)bytes_per_row * rows);

        for (int row = 0; row < rows; ++row) {
            const uint16_t *src = bitmap->pixels + (size_t)(y + row) * bitmap->width;
            uint8_t *dst = band + (size_t)row * bytes_per_row;
            memset(err_next, 0, ((size_t)width + 2) * sizeof(int16_t));
            for (int x = 0; x < width; ++x) {
                int value = pixel_luma(src[x]) + err_cur[x + 1];
                int output = value < 128 ? 0 : 255; /* nearest of black/white */
                if (output == 0) dst[x >> 3] |= (uint8_t)(0x80 >> (x & 7));
                int error = value - output;
                /* Floyd-Steinberg weights: 7/16 right, 3/16 below-left,
                 * 5/16 below, 1/16 below-right. */
                err_cur[x + 2] += (int16_t)(error * 7 / 16);
                err_next[x] += (int16_t)(error * 3 / 16);
                err_next[x + 1] += (int16_t)(error * 5 / 16);
                err_next[x + 2] += (int16_t)(error * 1 / 16);
            }
            int16_t *swap = err_cur;
            err_cur = err_next;
            err_next = swap;
        }

        uint8_t header[8] = {
            0x1d,
            0x76,
            0x30,
            0x00, /* GS v 0 m=0 */
            (uint8_t)(bytes_per_row & 0xff),
            (uint8_t)((bytes_per_row >> 8) & 0xff),
            (uint8_t)(rows & 0xff),
            (uint8_t)((rows >> 8) & 0xff),
        };
        result = printer_write(uart, header, sizeof(header));
        if (result == BRUCE_OK) result = printer_write(uart, band, (size_t)bytes_per_row * rows);
        if (result != BRUCE_OK) break;

        /* Same no-flow-control pacing as text: let this band leave the UART and
         * give the head time to burn it before sending the next one. */
        (void)uart__drain(uart, 4000);
        runtime__delay((uint32_t)rows); /* ~1 ms per dot row burned */

        if (back_pressed()) {
            *out_stopped = true;
            break;
        }
        y += rows;
    }

    free(err_cur);
    free(err_next);
    free(band);
    return result;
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

    image_bitmap_t scaled;
    bool have_scaled = false;
    const image_bitmap_t *to_print = &source;
    if (source.width > s_config.width) {
        if (image__bitmap_resize(&source, s_config.width, PRINTER_MAX_IMAGE_ROWS, &scaled) == BRUCE_OK) {
            have_scaled = true;
            to_print = &scaled;
        }
    }

    bruce_uart_id_t uart;
    if (printer_open(&uart) != BRUCE_OK) {
        if (have_scaled) image__bitmap_release(&scaled);
        image__bitmap_release(&source);
        dialog__message(
            BRUCE_DIALOG_ERROR, "Printer", "Could not open the UART line. Pick it again in Settings."
        );
        return;
    }

    dialog__message_show(BRUCE_DIALOG_INFO, "Printer", "Printing image... (Back to stop)");
    printer_init(uart);
    bool stopped = false;
    bruce_result_t result = print_bitmap(uart, to_print, &stopped);
    if (result == BRUCE_OK && !stopped) printer_feed(uart, s_config.feed);

    printer_finish(uart);
    if (have_scaled) image__bitmap_release(&scaled);
    image__bitmap_release(&source);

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
