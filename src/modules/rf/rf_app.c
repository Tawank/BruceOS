#include "rf_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "args.h"
#include "core_sdk/app_config.h"
#include "core_sdk/config.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/input.h"
#include "core_sdk/memory.h"
#include "core_sdk/notification.h"
#include "core_sdk/result.h"
#include "core_sdk/rf.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/storage.h"
#include "rf_decode.h"

#define RF_APP_TITLE_H 12
#define RF_APP_FOOTER_H 12
#define RF_APP_ROW_H 10
#define RF_APP_CHAR_W 6
#define RF_APP_TRACE_MIN_H 36
#define RF_APP_BAR_H 24 /* Touch buttons. */
#define RF_APP_TAP_PX 12
#define RF_APP_MIN_DBM (-110)
#define RF_APP_MAX_DBM (-30)
#define RF_APP_SIGNAL_DBM (-80) /* Weaker than this is noise. */
#define RF_APP_PEAK_DECAY 2     /* dB a peak falls each sweep. */
#define RF_APP_INPUT_MS 20 /* Between rounds. */
/* Pulses: 2048 readings 50 us apart, about 100 ms of a remote's signal. */
#define RF_APP_RAW_PERIOD_US 50u
#define RF_APP_RAW_SAMPLES 2048u
#define RF_APP_RAW_RISE_DB 15  /* On stands at least this far above the noise. */
#define RF_APP_RAW_HYSTERESIS 4 /* dB under the threshold before it counts as off again. */
#define RF_APP_RAW_MIN_RUN 2    /* Readings: shorter on or off runs are noise. */
#define RF_APP_RAW_MIN_PULSES 16 /* A remote's code has many more; noise rarely this many. */
#define RF_APP_PAD 6 /* Pixels left and right of the pulses. */
#define RF_APP_GAP_US 4300u /* Off this long separates a remote's frames (RCSwitch's nSeparationLimit). */
#define RF_APP_RAW_PULSES 256
#define RF_APP_RAW_WAIT_MS 10000 /* For a signal, in a terminal. */
#define RF_APP_NOTIFY_MS 4000 /* How long a notification shows; the same signal again within it isn't told. */
#define RF_APP_HISTORY 8 /* Captured signals kept in the list. */
#define RF_APP_RAW_MERGE_MS 1500 /* A RAW burst this soon after one on the same frequency is the same press. */
#define RF_APP_FOLLOW_DB 6 /* How much stronger another frequency must be for follow to move there. */
#define RF_APP_SAVE_DIR "/BruceRF"
#define RF_APP_SUB_MAX 4096

/* Where sub-GHz remotes, sensors and doorbells usually send. */
static const uint32_t RF_APP_FREQUENCIES_KHZ[] = {
    300000, 303875, 304250, 310000, 315000, 318000, 390000, 418000,
    433075, 433920, 434420, 434775, 438900, 868350, 915000,
};
#define RF_APP_FREQUENCY_COUNT (sizeof(RF_APP_FREQUENCIES_KHZ) / sizeof(RF_APP_FREQUENCIES_KHZ[0]))

/* What a capture holds: the noise floor, the strongest reading, and the
 * levels that turn it on and off again. */
typedef struct {
    int floor;
    int peak;
    int threshold;
    int threshold_off;
} rf_app_levels_t;

/* A captured signal in the list: decoded, or its raw pulses. */
typedef struct {
    uint32_t khz;
    bool have_code;
    rf_decode_code_t code;
    uint16_t repeats; /* Captures of the same code in a row (a held button). */
    uint64_t ms;      /* The last of them. */
    size_t pulse_count;
    int32_t pulses[RF_APP_RAW_PULSES];
} rf_app_capture_t;

/* The app's state and buffers, allocated while it runs. */
typedef struct {
    size_t module;
    bruce_rf_module_t info;
    uint32_t khz[RF_APP_FREQUENCY_COUNT];
    int16_t dbm[RF_APP_FREQUENCY_COUNT];
    int16_t peak[RF_APP_FREQUENCY_COUNT];
    size_t count;
    size_t first_row; /* Scrolled down to, when the rows don't fit. */
    size_t selected;  /* Whose pulses are captured. */
    bool follow;      /* The selection moves to the strongest signal. */
    int zoom;         /* Readings per pixel. */
    size_t offset;    /* The first reading on screen. */
    bool fit;         /* Zoomed to show the whole burst. */
    uint64_t burst_ms;  /* When it was captured. */
    size_t burst_first; /* The burst's first and last readings that are on. */
    size_t burst_last;
    bool have_burst;
    uint32_t burst_khz;
    size_t pulse_count; /* The burst's, in `pulses`. */
    bool have_code;
    rf_decode_code_t code;
    uint64_t told_ms; /* The last notification, and what it told about. */
    uint32_t told_khz;
    bool told_code;
    uint64_t told_value;
    int16_t touch_x; /* Where the finger went down. */
    int16_t touch_y;
    int16_t touch_last_x;
    bool touch_trace; /* Went down on the pulses: drags pan them. */
    bool touch_panned;
    bool exit;
    rf_app_capture_t history[RF_APP_HISTORY]; /* Newest first. */
    size_t history_count;
    bool list;           /* The top shows the captured signals, not the frequencies. */
    size_t list_selected; /* Shown below and saved. */
    size_t list_first;
    int8_t capture[RF_APP_RAW_SAMPLES];
    int8_t burst[RF_APP_RAW_SAMPLES]; /* The last capture with a signal, on screen. */
    uint8_t on[RF_APP_RAW_SAMPLES];   /* Each reading of a capture: on or off. */
    uint8_t burst_on[RF_APP_RAW_SAMPLES];
    rf_app_levels_t burst_levels;
    int32_t pulses[RF_APP_RAW_PULSES]; /* The burst's. */
    int32_t found[RF_APP_RAW_PULSES];  /* A capture's, until it proves a burst. */
    uint16_t histogram[128];
} rf_app_scan_t;

typedef enum {
    RF_APP_FOLLOW,
    RF_APP_ZOOM_OUT,
    RF_APP_ZOOM_IN,
    RF_APP_FIT,
    RF_APP_LIST,
    RF_APP_SAVE,
    RF_APP_EXIT,
} rf_app_action_t;

/* The touch buttons; tapping the pulses fits them. */
static const rf_app_action_t RF_APP_BAR[] = {RF_APP_FOLLOW, RF_APP_LIST, RF_APP_ZOOM_OUT,
                                             RF_APP_ZOOM_IN, RF_APP_SAVE, RF_APP_EXIT};
static const char *const RF_APP_BAR_LABELS[] = {"Follow", "List", "-", "+", "Save", "Exit"};
#define RF_APP_BAR_COUNT (sizeof(RF_APP_BAR) / sizeof(RF_APP_BAR[0]))


static bool rf_app__tunes(const bruce_rf_module_t *info, uint32_t khz) {
    for (uint8_t i = 0; i < info->band_count; ++i) {
        if (khz >= info->bands[i].min_khz && khz <= info->bands[i].max_khz) return true;
    }
    return false;
}

/* By name, or the first one no other app holds. */
static bruce_result_t rf_app__find(const char *name, size_t *out_index, bruce_rf_module_t *out_info) {
    size_t count = rf__count();
    for (size_t i = 0; i < count; ++i) {
        if (rf__info(i, out_info) != BRUCE_OK) continue;
        if (name != NULL ? strcmp(out_info->name, name) == 0 : !out_info->in_use) {
            *out_index = i;
            return BRUCE_OK;
        }
    }
    return count == 0 || name != NULL ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_BUSY;
}

static bruce_result_t rf_app__sweep(rf_app_scan_t *scan) {
    for (size_t i = 0; i < scan->count; ++i) {
        bruce_result_t result = rf__rssi(scan->module, scan->khz[i], &scan->dbm[i]);
        if (result != BRUCE_OK) return result;
        int16_t decayed = (int16_t)(scan->peak[i] - RF_APP_PEAK_DECAY);
        scan->peak[i] = scan->dbm[i] > decayed ? scan->dbm[i] : decayed;
    }
    return BRUCE_OK;
}

/* The strongest frequency over the noise; `scan->count` when none. */
static size_t rf_app__strongest(const rf_app_scan_t *scan) {
    size_t strongest = scan->count;
    for (size_t i = 0; i < scan->count; ++i) {
        if (scan->dbm[i] >= RF_APP_SIGNAL_DBM && (strongest == scan->count || scan->dbm[i] > scan->dbm[strongest])) {
            strongest = i;
        }
    }
    return strongest;
}

static rf_app_levels_t rf_app__levels(uint16_t histogram[128], const int8_t *dbm, size_t count) {
    memset(histogram, 0, 128 * sizeof(histogram[0]));
    rf_app_levels_t levels = {.peak = -128};
    for (size_t i = 0; i < count; ++i) {
        histogram[-dbm[i] & 0x7F]++;
        if (dbm[i] > levels.peak) levels.peak = dbm[i];
    }
    /* The floor: the quietest fifth of the readings, so a burst filling
     * most of the capture still stands out from it. */
    size_t seen = 0;
    for (int bin = 127; bin >= 0; --bin) {
        seen += histogram[bin];
        if (seen * 5 >= count) {
            levels.floor = -bin;
            break;
        }
    }
    int middle = levels.floor + (levels.peak - levels.floor) / 2;
    levels.threshold = middle > levels.floor + RF_APP_RAW_RISE_DB ? middle : levels.floor + RF_APP_RAW_RISE_DB;
    levels.threshold_off = levels.threshold - RF_APP_RAW_HYSTERESIS;
    return levels;
}

/* On or off for each reading, with hysteresis; then runs shorter than
 * RF_APP_RAW_MIN_RUN take their neighbours' level, since the instant RSSI
 * jumps around in noise. */
static void rf_app__states(const int8_t *dbm, size_t count, const rf_app_levels_t *levels, uint8_t *on) {
    bool level = false;
    for (size_t i = 0; i < count; ++i) {
        level = level ? dbm[i] >= levels->threshold_off : dbm[i] >= levels->threshold;
        on[i] = level;
    }
    for (size_t start = 0; start < count;) {
        size_t end = start;
        while (end < count && on[end] == on[start]) end++;
        if (start > 0 && end - start < RF_APP_RAW_MIN_RUN) memset(on + start, on[start - 1], end - start);
        start = end;
    }
}

/* On and off times in us, on positive and off negative (as a .sub file's
 * RAW_Data), from the first on to the last. */
static size_t rf_app__pulses(const uint8_t *on, size_t count, int32_t *out, size_t max) {
    size_t first = 0, last = 0;
    while (first < count && !on[first]) first++;
    for (size_t i = first; i < count; ++i) {
        if (on[i]) last = i;
    }
    size_t n = 0, run_start = first;
    for (size_t i = first + 1; i <= last + 1 && first < count && n < max; ++i) {
        if (i <= last && on[i] == on[run_start]) continue;
        int32_t us = (int32_t)((i - run_start) * RF_APP_RAW_PERIOD_US);
        out[n++] = on[run_start] ? us : -us;
        run_start = i;
    }
    return n;
}

static int rf_app__bar_width(int dbm, int width) {
    if (dbm <= RF_APP_MIN_DBM) return 0;
    if (dbm >= RF_APP_MAX_DBM) return width;
    return (dbm - RF_APP_MIN_DBM) * width / (RF_APP_MAX_DBM - RF_APP_MIN_DBM);
}

/* The status line, then the hint line, or the touch buttons. */
static int rf_app__footer_h(void) { return RF_APP_FOOTER_H + (input__has_touch() ? RF_APP_BAR_H : RF_APP_FOOTER_H); }

/* Rows of frequencies fill the top; the pulses take a third below, at least RF_APP_TRACE_MIN_H. */
static int rf_app__rows(int height) {
    int space = height - RF_APP_TITLE_H - rf_app__footer_h() - 4;
    int trace = space / 3 > RF_APP_TRACE_MIN_H ? space / 3 : RF_APP_TRACE_MIN_H;
    int rows = (space - trace) / RF_APP_ROW_H;
    return rows > 1 ? rows : 1;
}

/* One line for a captured signal: frequency, then its code or pulse count. */
static void rf_app__describe(const rf_app_capture_t *capture, char *out, size_t size) {
    int n = snprintf(out, size, "%3u.%03u ", (unsigned)(capture->khz / 1000u), (unsigned)(capture->khz % 1000u));
    if (n < 0 || (size_t)n >= size) return;
    if (capture->have_code) {
        char name[16], value[20];
        rf_decode__name(capture->code.protocol, name, sizeof(name));
        rf_decode__hex(capture->code.value, value, sizeof(value));
        snprintf(out + n, size - (size_t)n, "%s %s", name, value);
    } else {
        snprintf(out + n, size - (size_t)n, "RAW %u pulses", (unsigned)capture->pulse_count);
    }
}

static void rf_app__draw_list(const rf_app_scan_t *scan, int width, int rows, uint16_t primary, uint16_t background,
                              uint16_t text) {
    char line[48];
    if (scan->history_count == 0) {
        (void)display__set_text_color(text);
        (void)display__set_cursor(2, RF_APP_TITLE_H + 3);
        (void)display__print("Nothing captured yet");
        return;
    }
    for (int row = 0; row < rows && scan->list_first + (size_t)row < scan->history_count; ++row) {
        size_t i = scan->list_first + (size_t)row;
        const rf_app_capture_t *capture = &scan->history[i];
        int y = RF_APP_TITLE_H + 2 + row * RF_APP_ROW_H;
        bool selected = i == scan->list_selected;
        if (selected) (void)display__fill_rect(0, (int16_t)y, (int16_t)width, RF_APP_ROW_H - 1, primary);
        (void)display__set_text_color(selected ? background : text);
        (void)display__set_cursor(2, (int16_t)(y + 1));
        rf_app__describe(capture, line, sizeof(line));
        (void)display__print(line);
        if (capture->repeats > 1) {
            snprintf(line, sizeof(line), "x%u", capture->repeats);
            (void)display__set_cursor((int16_t)(width - (int)strlen(line) * RF_APP_CHAR_W - 2), (int16_t)(y + 1));
            (void)display__print(line);
        }
    }
}

static void rf_app__draw_rows(const rf_app_scan_t *scan, int width, int rows, uint16_t primary, uint16_t background,
                              uint16_t text) {
    if (scan->list) {
        rf_app__draw_list(scan, width, rows, primary, background, text);
        return;
    }
    char line[16];
    int label_w = 8 * RF_APP_CHAR_W; /* "433.920 " */
    int value_w = 5 * RF_APP_CHAR_W; /* " -110" */
    int bar_x = 2 + label_w;
    int bar_w = width - bar_x - value_w - 2;
    for (int row = 0; row < rows && scan->first_row + (size_t)row < scan->count; ++row) {
        size_t i = scan->first_row + (size_t)row;
        int y = RF_APP_TITLE_H + 2 + row * RF_APP_ROW_H;
        bool selected = i == scan->selected;
        if (selected) (void)display__fill_rect(0, (int16_t)y, (int16_t)(label_w), RF_APP_ROW_H - 1, primary);
        (void)display__set_text_color(selected ? background : text);
        (void)display__set_cursor(2, (int16_t)(y + 1));
        snprintf(line, sizeof(line), "%3u.%03u", (unsigned)(scan->khz[i] / 1000u), (unsigned)(scan->khz[i] % 1000u));
        (void)display__print(line);
        (void)display__draw_rect((int16_t)bar_x, (int16_t)y, (int16_t)bar_w, RF_APP_ROW_H - 2, primary);
        int filled = rf_app__bar_width(scan->dbm[i], bar_w);
        if (filled > 0) (void)display__fill_rect((int16_t)bar_x, (int16_t)y, (int16_t)filled, RF_APP_ROW_H - 2, primary);
        int peak = rf_app__bar_width(scan->peak[i], bar_w);
        if (peak > 0) (void)display__fill_rect((int16_t)(bar_x + peak - 1), (int16_t)y, 2, RF_APP_ROW_H - 2, text);
        (void)display__set_text_color(text);
        snprintf(line, sizeof(line), "%5d", scan->dbm[i]);
        (void)display__set_cursor((int16_t)(width - value_w - 2), (int16_t)(y + 1));
        (void)display__print(line);
    }
}

/* Where the pulses go: between the frequency rows and the footer. */
static void rf_app__trace_area(int height, int rows, int *out_top, int *out_bottom) {
    *out_top = RF_APP_TITLE_H + 4 + rows * RF_APP_ROW_H;
    *out_bottom = height - rf_app__footer_h() - 2;
}

static int rf_app__trace_w(void) {
    int w = display__width() - 2 * RF_APP_PAD;
    return w > 1 ? w : 1;
}

static size_t rf_app__visible(const rf_app_scan_t *scan) { return (size_t)rf_app__trace_w() * (size_t)scan->zoom; }

/* Zoomed out as far as the whole capture. */
static int rf_app__zoom_max(void) { return (int)((RF_APP_RAW_SAMPLES + (size_t)rf_app__trace_w() - 1) / (size_t)rf_app__trace_w()); }

static void rf_app__clamp(rf_app_scan_t *scan) {
    size_t visible = rf_app__visible(scan);
    if (visible >= RF_APP_RAW_SAMPLES) scan->offset = 0;
    else if (scan->offset > RF_APP_RAW_SAMPLES - visible) scan->offset = RF_APP_RAW_SAMPLES - visible;
}

/* Centres `center` on screen. */
static void rf_app__center(rf_app_scan_t *scan, size_t center) {
    size_t half = rf_app__visible(scan) / 2;
    scan->offset = center > half ? center - half : 0;
    rf_app__clamp(scan);
}

/* The whole burst, with a little before and after it. */
static void rf_app__fit(rf_app_scan_t *scan) {
    size_t margin = (scan->burst_last - scan->burst_first) / 16 + 4;
    size_t low = scan->burst_first > margin ? scan->burst_first - margin : 0;
    size_t high = scan->burst_last + margin < RF_APP_RAW_SAMPLES ? scan->burst_last + margin : RF_APP_RAW_SAMPLES - 1;
    size_t w = (size_t)rf_app__trace_w();
    int zoom = (int)((high - low + 1 + w - 1) / w);
    scan->zoom = zoom < 1 ? 1 : zoom > rf_app__zoom_max() ? rf_app__zoom_max() : zoom;
    scan->fit = true;
    rf_app__center(scan, (low + high) / 2);
}

/* Twice as close or as far, around the middle of the screen. */
static void rf_app__zoom(rf_app_scan_t *scan, bool in) {
    size_t center = scan->offset + rf_app__visible(scan) / 2;
    if (in) scan->zoom = scan->zoom > 1 ? scan->zoom / 2 : 1;
    else scan->zoom = scan->zoom * 2 < rf_app__zoom_max() ? scan->zoom * 2 : rf_app__zoom_max();
    scan->fit = false;
    rf_app__center(scan, center);
}

static void rf_app__pan(rf_app_scan_t *scan, long readings) {
    long offset = (long)scan->offset + readings;
    scan->offset = offset > 0 ? (size_t)offset : 0;
    scan->fit = false;
    rf_app__clamp(scan);
}

/* Signal strength over time, on/off (over the threshold) below it, and a
 * bar of the whole capture showing where the burst is and what's on screen. */
static void rf_app__draw_pulses(const rf_app_scan_t *scan, int width, int top, int bottom, uint16_t primary,
                                uint16_t text) {
    const rf_app_levels_t *levels = &scan->burst_levels;
    int zoom = scan->zoom;
    int w = width - 2 * RF_APP_PAD;
    int overview_y = bottom - 3;
    int trace_h = (overview_y - 3 - top) * 2 / 3;
    int wave_high = top + trace_h + 3, wave_low = overview_y - 4;
    int threshold_y = top + trace_h - rf_app__bar_width(levels->threshold, trace_h);
    int previous_y = -1;
    for (int j = 0; j < w; ++j) {
        size_t i = scan->offset + (size_t)j * (size_t)zoom;
        if (i >= RF_APP_RAW_SAMPLES) break;
        int x = RF_APP_PAD + j;
        int strongest = -128;
        bool on = false;
        for (int k = 0; k < zoom && i + (size_t)k < RF_APP_RAW_SAMPLES; ++k) {
            if (scan->burst[i + (size_t)k] > strongest) strongest = scan->burst[i + (size_t)k];
            on = on || scan->burst_on[i + (size_t)k];
        }
        int h = rf_app__bar_width(strongest, trace_h);
        if (h > 0) (void)display__fill_rect((int16_t)x, (int16_t)(top + trace_h - h), 1, (int16_t)h, primary);
        if (j % 4 == 0) (void)display__fill_rect((int16_t)x, (int16_t)threshold_y, 2, 1, text);
        /* Dashed lines where the burst starts and ends. */
        bool edge = (scan->burst_first >= i && scan->burst_first < i + (size_t)zoom) ||
                    (scan->burst_last >= i && scan->burst_last < i + (size_t)zoom);
        for (int y = top; edge && y < wave_low; y += 4) (void)display__fill_rect((int16_t)x, (int16_t)y, 1, 2, text);
        int y = on ? wave_high : wave_low;
        if (previous_y >= 0 && y != previous_y) {
            (void)display__draw_line((int16_t)x, (int16_t)wave_high, (int16_t)x, (int16_t)wave_low, text);
        }
        (void)display__fill_rect((int16_t)x, (int16_t)y, 1, 1, text);
        previous_y = y;
    }
    int burst_x = RF_APP_PAD + (int)(scan->burst_first * (size_t)w / RF_APP_RAW_SAMPLES);
    int burst_w = (int)((scan->burst_last - scan->burst_first) * (size_t)w / RF_APP_RAW_SAMPLES) + 1;
    int view_x = RF_APP_PAD + (int)(scan->offset * (size_t)w / RF_APP_RAW_SAMPLES);
    size_t visible = rf_app__visible(scan) < RF_APP_RAW_SAMPLES ? rf_app__visible(scan) : RF_APP_RAW_SAMPLES;
    int view_w = (int)(visible * (size_t)w / RF_APP_RAW_SAMPLES);
    (void)display__fill_rect(RF_APP_PAD, (int16_t)(overview_y + 1), (int16_t)w, 1, primary);
    (void)display__fill_rect((int16_t)burst_x, (int16_t)overview_y, (int16_t)burst_w, 3, text);
    (void)display__draw_rect((int16_t)(view_x - 1), (int16_t)(overview_y - 1), (int16_t)(view_w + 2), 5, primary);
}

static void rf_app__draw(const rf_app_scan_t *scan) {
    uint16_t background = config__get_color_background();
    uint16_t primary = config__get_color_primary();
    uint16_t text = config__get_color_text();
    int width = display__width();
    int height = display__height();
    int rows = rf_app__rows(height);
    if (display__begin_frame() != BRUCE_OK) return;
    (void)display__fill_screen(background);
    (void)display__set_text_size(1);
    (void)display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
    (void)display__fill_rect(0, 0, (int16_t)width, RF_APP_TITLE_H, primary);
    (void)display__set_text_color(background);
    (void)display__set_cursor(2, 2);
    char line[64];
    if (scan->list) {
        snprintf(line, sizeof(line), "RF captured %u/%u  %d us/px%s", (unsigned)(scan->history_count ? scan->list_selected + 1 : 0),
                 (unsigned)scan->history_count, scan->zoom * (int)RF_APP_RAW_PERIOD_US, scan->fit ? " fit" : "");
    } else {
        snprintf(line, sizeof(line), "RF %s  %s  %d us/px%s", scan->info.chip, scan->follow ? "follow" : "fixed",
                 scan->zoom * (int)RF_APP_RAW_PERIOD_US, scan->fit ? " fit" : "");
    }
    (void)display__print(line);

    rf_app__draw_rows(scan, width, rows, primary, background, text);
    int footer = height - rf_app__footer_h();
    int top, bottom;
    rf_app__trace_area(height, rows, &top, &bottom);
    (void)display__draw_line(0, (int16_t)(top - 2), (int16_t)(width - 1), (int16_t)(top - 2), primary);
    if (scan->have_burst) rf_app__draw_pulses(scan, width, top, bottom, primary, text);

    (void)display__set_text_color(text);
    if (scan->have_code) {
        char name[16], value[20];
        rf_decode__name(scan->code.protocol, name, sizeof(name));
        rf_decode__hex(scan->code.value, value, sizeof(value));
        snprintf(line, sizeof(line), "%s %ub %s %luus", name, scan->code.bits, value, (unsigned long)scan->code.pulse_us);
    } else if (scan->have_burst) {
        int32_t shortest = 0;
        for (size_t i = 0; i < scan->pulse_count; ++i) {
            int32_t us = abs(scan->pulses[i]);
            if (shortest == 0 || us < shortest) shortest = us;
        }
        snprintf(line, sizeof(line), "%u.%03u RAW %u pulses min %ldus", (unsigned)(scan->burst_khz / 1000u),
                 (unsigned)(scan->burst_khz % 1000u), (unsigned)scan->pulse_count, (long)shortest);
    } else {
        snprintf(line, sizeof(line), "%s", scan->follow ? "Waiting for a signal..." : "No pulses here yet");
    }
    (void)display__set_cursor(2, (int16_t)(footer + 2));
    (void)display__print(line);
    if (input__has_touch()) {
        int y = footer + RF_APP_FOOTER_H;
        for (int i = 0; i < (int)RF_APP_BAR_COUNT; ++i) {
            int x = width * i / (int)RF_APP_BAR_COUNT;
            int w = width * (i + 1) / (int)RF_APP_BAR_COUNT - x;
            bool lit = (RF_APP_BAR[i] == RF_APP_FOLLOW && scan->follow) || (RF_APP_BAR[i] == RF_APP_LIST && scan->list);
            if (lit) (void)display__fill_rect((int16_t)(x + 1), (int16_t)(y + 1), (int16_t)(w - 2), RF_APP_BAR_H - 2, primary);
            else (void)display__draw_rect((int16_t)(x + 1), (int16_t)(y + 1), (int16_t)(w - 2), RF_APP_BAR_H - 2, primary);
            (void)display__set_text_color(lit ? background : text);
            (void)display__set_cursor((int16_t)(x + (w - (int)strlen(RF_APP_BAR_LABELS[i]) * RF_APP_CHAR_W) / 2),
                                      (int16_t)(y + (RF_APP_BAR_H - RF_APP_ROW_H) / 2));
            (void)display__print(RF_APP_BAR_LABELS[i]);
        }
    } else {
        (void)display__set_cursor(2, (int16_t)(footer + RF_APP_FOOTER_H + 2));
        (void)display__print(input__has_keyboard() ? "^v pick  Tab list  +/- zoom  OK menu" : "Prev/Next: pick  OK: menu");
    }
    (void)display__present();
}

static bool rf_app__is_back(const bruce_input_event_t *event) {
    bool key = event->type == BRUCE_INPUT_KEY && event->value != event->code;
    return (event->code == BRUCE_INPUT_CODE_BACK && (key || event->type != BRUCE_INPUT_KEY)) ||
           event->code == BRUCE_INPUT_CODE_BUTTON_B;
}

static void rf_app__select(rf_app_scan_t *scan, size_t selected, int rows) {
    if (selected != scan->selected) scan->have_burst = scan->have_code = false;
    scan->selected = selected;
    if (scan->selected < scan->first_row) scan->first_row = scan->selected;
    if (scan->selected >= scan->first_row + (size_t)rows) scan->first_row = scan->selected - (size_t)rows + 1;
}

static bruce_result_t rf_app__write_sub(const rf_app_capture_t *capture, char *sub, char *out_path, size_t path_size) {
    size_t length = rf_decode__sub(capture->khz, capture->have_code ? &capture->code : NULL, capture->pulses,
                                   capture->pulse_count, sub, RF_APP_SUB_MAX);
    if (length == 0) return BRUCE_ERR_RESOURCE_LIMIT;
    char name[16] = "raw";
    if (capture->have_code) rf_decode__name(capture->code.protocol, name, sizeof(name));
    (void)storage__mkdir(RF_APP_SAVE_DIR);
    bool exists = true;
    for (int n = 1; exists && n < 1000; ++n) {
        snprintf(out_path, path_size, "%s/%s_%d.sub", RF_APP_SAVE_DIR, name, n);
        if (storage__exists(out_path, &exists) != BRUCE_OK) return BRUCE_ERR_IO;
    }
    if (exists) return BRUCE_ERR_RESOURCE_LIMIT;
    bruce_file_id_t file = BRUCE_FILE_ID_INVALID;
    bruce_result_t result = storage__open(out_path, BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE, &file);
    if (result != BRUCE_OK) return result;
    size_t written = 0;
    result = storage__write(file, sub, length, &written);
    bruce_result_t closed = storage__close(file);
    if (result == BRUCE_OK && written != length) result = BRUCE_ERR_IO;
    return result == BRUCE_OK ? closed : result;
}

/* Writes a captured signal to /BruceRF: its code when decoded, else the raw pulses.
 * Sets `out_path` to where. */
static bruce_result_t rf_app__save(const rf_app_scan_t *scan, char *out_path, size_t path_size) {
    if (scan->history_count == 0) return BRUCE_ERR_NOT_FOUND;
    char *sub = memory__malloc(RF_APP_SUB_MAX);
    if (sub == NULL) return BRUCE_ERR_NO_MEMORY;
    /* The one in the list, else the newest (the one on screen). */
    const rf_app_capture_t *capture = &scan->history[scan->list ? scan->list_selected : 0];
    bruce_result_t result = rf_app__write_sub(capture, sub, out_path, path_size);
    memory__free(sub);
    return result;
}

static void rf_app__save_gui(const rf_app_scan_t *scan) {
    char path[64], message[96];
    bruce_result_t result = rf_app__save(scan, path, sizeof(path));
    if (result == BRUCE_OK) snprintf(message, sizeof(message), "Saved %s", path);
    else if (result == BRUCE_ERR_NOT_FOUND) snprintf(message, sizeof(message), "No signal to save yet");
    else snprintf(message, sizeof(message), "Saving failed: %s", result__to_string(result));
    (void)dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR, "RF", message);
}

/* Shows captured signal `index` below: its pulses as on/off at a flat
 * level (the strengths aren't kept), its code on the status line. */
static void rf_app__show(rf_app_scan_t *scan, size_t index) {
    if (index >= scan->history_count) return;
    const rf_app_capture_t *capture = &scan->history[index];
    size_t at = 8; /* A little quiet first. */
    scan->burst_first = at;
    scan->burst_last = at;
    memset(scan->burst_on, 0, sizeof(scan->burst_on));
    for (size_t i = 0; i < capture->pulse_count && at < RF_APP_RAW_SAMPLES; ++i) {
        size_t n = (size_t)abs(capture->pulses[i]) / RF_APP_RAW_PERIOD_US;
        if (n == 0) n = 1;
        if (n > RF_APP_RAW_SAMPLES - at) n = RF_APP_RAW_SAMPLES - at;
        if (capture->pulses[i] > 0) {
            memset(scan->burst_on + at, 1, n);
            scan->burst_last = at + n - 1;
        }
        at += n;
    }
    for (size_t i = 0; i < RF_APP_RAW_SAMPLES; ++i) scan->burst[i] = (int8_t)(scan->burst_on[i] ? -45 : -105);
    scan->burst_levels = (rf_app_levels_t){.floor = -105, .peak = -45, .threshold = -75, .threshold_off = -79};
    scan->have_burst = true;
    scan->burst_khz = capture->khz;
    scan->have_code = capture->have_code;
    scan->code = capture->code;
    scan->pulse_count = capture->pulse_count;
    memcpy(scan->pulses, capture->pulses, capture->pulse_count * sizeof(capture->pulses[0]));
    if (scan->fit) rf_app__fit(scan);
    else rf_app__clamp(scan);
}

static void rf_app__list_select(rf_app_scan_t *scan, size_t index, int rows) {
    if (index >= scan->history_count) return;
    scan->list_selected = index;
    if (index < scan->list_first) scan->list_first = index;
    if (index >= scan->list_first + (size_t)rows) scan->list_first = index - (size_t)rows + 1;
    scan->fit = true;
    rf_app__show(scan, index);
}

/* Adds what was just captured to the list, newest first. A held button
 * repeats its code, and a RAW burst right after one on the same frequency
 * is the same press: those update the newest entry instead. */
static void rf_app__remember(rf_app_scan_t *scan, uint64_t now) {
    rf_app_capture_t *newest = scan->history_count > 0 ? &scan->history[0] : NULL;
    bool same_code = newest != NULL && scan->have_code && newest->have_code && newest->khz == scan->burst_khz &&
                     newest->code.protocol == scan->code.protocol && newest->code.bits == scan->code.bits &&
                     newest->code.value == scan->code.value;
    bool same_raw = newest != NULL && !scan->have_code && !newest->have_code && newest->khz == scan->burst_khz &&
                    now - newest->ms < RF_APP_RAW_MERGE_MS;
    if (!same_code && !same_raw) {
        if (scan->history_count < RF_APP_HISTORY) scan->history_count++;
        memmove(&scan->history[1], &scan->history[0], (scan->history_count - 1) * sizeof(scan->history[0]));
        newest = &scan->history[0];
        *newest = (rf_app_capture_t){.khz = scan->burst_khz, .have_code = scan->have_code, .code = scan->code};
        /* The list keeps pointing at what was picked, unless that was the newest. */
        if (scan->list_selected > 0 && scan->list_selected + 1 < scan->history_count) scan->list_selected++;
    }
    newest->repeats = same_code ? newest->repeats + 1 : 1;
    newest->ms = now;
    newest->pulse_count = scan->pulse_count;
    memcpy(newest->pulses, scan->pulses, scan->pulse_count * sizeof(scan->pulses[0]));
}

/* Where to start next time: the frequency picked, or following. */
static void rf_app__remember_choice(const rf_app_scan_t *scan) {
    (void)app_config__set_bool("rf", "follow", scan->follow);
    (void)app_config__set_int("rf", "frequency_khz", (int)scan->khz[scan->selected]);
}

static void rf_app__act(rf_app_scan_t *scan, rf_app_action_t action) {
    if (action == RF_APP_FOLLOW) {
        scan->follow = true;
        rf_app__remember_choice(scan);
    } else if (action == RF_APP_LIST) {
        scan->list = !scan->list;
        scan->fit = true;
        /* Back on the frequencies, the newest is what's on screen. */
        rf_app__show(scan, scan->list ? scan->list_selected : 0);
    } else if (action == RF_APP_ZOOM_IN && scan->have_burst) rf_app__zoom(scan, true);
    else if (action == RF_APP_ZOOM_OUT && scan->have_burst) rf_app__zoom(scan, false);
    else if (action == RF_APP_FIT && scan->have_burst) rf_app__fit(scan);
    else if (action == RF_APP_SAVE) rf_app__save_gui(scan);
    else if (action == RF_APP_EXIT) scan->exit = true;
}

/* Select's menu: what three-button devices have no keys for. */
static void rf_app__menu(rf_app_scan_t *scan) {
    static const bruce_dialog_choice_t choices[] = {
        {.label = "Follow strongest",   .value = "follow"},
        {.label = "Zoom in",            .value = "in"    },
        {.label = "Zoom out",           .value = "out"   },
        {.label = "Show whole signal",  .value = "fit"   },
        {.label = "Captured / freqs",   .value = "list"  },
        {.label = "Save .sub",          .value = "save"  },
        {.label = "Exit",               .value = "exit"  },
        {.label = "Back",               .value = "back"  },
    };
    static const rf_app_action_t actions[] = {RF_APP_FOLLOW, RF_APP_ZOOM_IN, RF_APP_ZOOM_OUT, RF_APP_FIT,
                                              RF_APP_LIST,   RF_APP_SAVE,    RF_APP_EXIT};
    size_t selected = 0;
    if (dialog__choice("RF", NULL, choices, sizeof(choices) / sizeof(choices[0]), &selected) != BRUCE_OK) return;
    if (selected < sizeof(actions) / sizeof(actions[0])) rf_app__act(scan, actions[selected]);
}

/* A tap on a frequency picks it; on the bar, its button. A drag on the
 * pulses pans them, and a tap there shows the whole burst again. */
static void rf_app__touch(rf_app_scan_t *scan, const bruce_input_event_t *event, int rows) {
    int height = display__height();
    if (event->action == BRUCE_INPUT_PRESS) {
        int top, bottom;
        rf_app__trace_area(height, rows, &top, &bottom);
        scan->touch_x = scan->touch_last_x = event->x;
        scan->touch_y = event->y;
        scan->touch_trace = scan->have_burst && event->y >= top && event->y < bottom;
        scan->touch_panned = false;
        return;
    }
    bool moved = abs(event->x - scan->touch_x) > RF_APP_TAP_PX || abs(event->y - scan->touch_y) > RF_APP_TAP_PX;
    if (scan->touch_trace) {
        if (moved || scan->touch_panned) {
            rf_app__pan(scan, -(long)(event->x - scan->touch_last_x) * scan->zoom);
            scan->touch_last_x = event->x;
            scan->touch_panned = true;
        }
        if (event->action == BRUCE_INPUT_RELEASE && !scan->touch_panned) rf_app__fit(scan);
        return;
    }
    if (event->action != BRUCE_INPUT_RELEASE || moved) return;
    int bar_y = height - RF_APP_BAR_H;
    int row = (event->y - RF_APP_TITLE_H - 2) / RF_APP_ROW_H;
    if (event->y >= bar_y) {
        int button = event->x * (int)RF_APP_BAR_COUNT / display__width();
        if (button >= 0 && button < (int)RF_APP_BAR_COUNT) rf_app__act(scan, RF_APP_BAR[button]);
    } else if (event->y >= RF_APP_TITLE_H + 2 && row < rows && scan->list) {
        rf_app__list_select(scan, scan->list_first + (size_t)row, rows);
    } else if (event->y >= RF_APP_TITLE_H + 2 && row < rows && scan->first_row + (size_t)row < scan->count) {
        scan->follow = false;
        rf_app__select(scan, scan->first_row + (size_t)row, rows);
        rf_app__remember_choice(scan);
    }
}

static void rf_app__handle(rf_app_scan_t *scan, const bruce_input_event_t *event, int rows) {
    if (event->type == BRUCE_INPUT_TOUCH) {
        rf_app__touch(scan, event, rows);
        return;
    }
    if (event->action != BRUCE_INPUT_PRESS) return;
    if (rf_app__is_back(event)) {
        scan->exit = true;
        return;
    }
    bool key = event->type != BRUCE_INPUT_KEY || event->value != event->code;
    int32_t code = event->code;
    bool up = key && (code == BRUCE_INPUT_CODE_UP || code == BRUCE_INPUT_CODE_PREV);
    bool down = key && (code == BRUCE_INPUT_CODE_DOWN || code == BRUCE_INPUT_CODE_NEXT);
    if (scan->list && (up || down)) {
        if (up && scan->list_selected > 0) rf_app__list_select(scan, scan->list_selected - 1, rows);
        if (down) rf_app__list_select(scan, scan->list_selected + 1, rows);
    } else if (up || down) {
        scan->follow = false;
        if (up) rf_app__select(scan, scan->selected > 0 ? scan->selected - 1 : scan->count - 1, rows);
        else rf_app__select(scan, (scan->selected + 1) % scan->count, rows);
        rf_app__remember_choice(scan);
    } else if (!key && (code == '\t' || code == 'l')) {
        rf_app__act(scan, RF_APP_LIST);
    } else if (key && code == BRUCE_INPUT_CODE_LEFT && scan->have_burst) {
        rf_app__pan(scan, -(long)(rf_app__visible(scan) / 4));
    } else if (key && code == BRUCE_INPUT_CODE_RIGHT && scan->have_burst) {
        rf_app__pan(scan, (long)(rf_app__visible(scan) / 4));
    } else if (!key && (code == '+' || code == '=')) {
        rf_app__act(scan, RF_APP_ZOOM_IN);
    } else if (!key && code == '-') {
        rf_app__act(scan, RF_APP_ZOOM_OUT);
    } else if (code == BRUCE_INPUT_CODE_SELECT || code == BRUCE_INPUT_CODE_BUTTON_A || code == '\r') {
        rf_app__menu(scan);
    }
}

/* The part of the burst to show: from its first on to its last, but a
 * remote repeats its frames and the capture starts and stops anywhere, so
 * when it began or ended mid-signal, from the first gap and to the last. */
static void rf_app__span(rf_app_scan_t *scan) {
    const uint8_t *on = scan->burst_on;
    size_t gap = RF_APP_GAP_US / RF_APP_RAW_PERIOD_US;
    size_t first = 0, last = 0;
    while (first < RF_APP_RAW_SAMPLES && !on[first]) first++;
    for (size_t i = first; i < RF_APP_RAW_SAMPLES; ++i) {
        if (on[i]) last = i;
    }
    size_t after_gap = 0, before_gap = 0; /* The first on after a gap, the last on before one. */
    for (size_t i = first; i < last;) {
        size_t end = i;
        while (end < last && on[end] == on[i]) end++;
        if (!on[i] && end - i >= gap) {
            if (after_gap == 0) after_gap = end;
            before_gap = i - 1;
        }
        i = end;
    }
    scan->burst_first = first;
    scan->burst_last = last;
    if (first < gap && after_gap != 0) scan->burst_first = after_gap;
    if (RF_APP_RAW_SAMPLES - 1 - last < gap && before_gap > scan->burst_first) scan->burst_last = before_gap;
}

/* Keeps the capture when it holds a burst: clearly over the noise, with
 * many pulses that last. Then its pulses, and its code when one decodes;
 * a burst that decoded stays over newer ones of the same press that don't
 * (a frame cut by the capture's ends, or one bad reading). Each kept burst
 * goes in the list. */
static bool rf_app__take_burst(rf_app_scan_t *scan, uint32_t khz) {
    rf_app_levels_t levels = rf_app__levels(scan->histogram, scan->capture, RF_APP_RAW_SAMPLES);
    if (levels.peak - levels.floor < RF_APP_RAW_RISE_DB) return false;
    rf_app__states(scan->capture, RF_APP_RAW_SAMPLES, &levels, scan->on);
    size_t count = rf_app__pulses(scan->on, RF_APP_RAW_SAMPLES, scan->found, RF_APP_RAW_PULSES);
    if (count < RF_APP_RAW_MIN_PULSES) return false;
    /* Times are off by up to a reading at each edge. */
    rf_decode_code_t code;
    bool decoded = rf_decode__rcswitch(scan->found, count, 2 * RF_APP_RAW_PERIOD_US, &code);
    uint64_t now = runtime__now();
    /* A decoded burst stays while the same press goes on (bursts keep coming). */
    bool keep = scan->have_code && !decoded && scan->burst_khz == khz && now - scan->burst_ms < RF_APP_RAW_MERGE_MS;
    if (keep) {
        scan->burst_ms = now;
        if (scan->history_count > 0) scan->history[0].ms = now;
        return true;
    }
    memcpy(scan->burst, scan->capture, sizeof(scan->burst));
    memcpy(scan->burst_on, scan->on, sizeof(scan->burst_on));
    memcpy(scan->pulses, scan->found, count * sizeof(scan->found[0]));
    scan->burst_levels = levels;
    rf_app__span(scan);
    if (scan->fit) rf_app__fit(scan);
    else rf_app__clamp(scan);
    scan->have_burst = true;
    scan->burst_khz = khz;
    scan->pulse_count = count;
    scan->have_code = decoded;
    if (decoded) scan->code = code;
    scan->burst_ms = now;
    rf_app__remember(scan, now);
    return true;
}

/* In the background, a burst is told in a notification; the same one
 * repeating (a held remote) only once a notification has gone. */
static void rf_app__notify(rf_app_scan_t *scan) {
    uint64_t now = runtime__now();
    bool same = scan->told_khz == scan->burst_khz && scan->told_code == scan->have_code &&
                (!scan->have_code || scan->told_value == scan->code.value);
    if (same && now - scan->told_ms < RF_APP_NOTIFY_MS) return;
    char text[BRUCE_NOTIFICATION_TEXT_MAX];
    if (scan->have_code) {
        char name[16], value[20];
        rf_decode__name(scan->code.protocol, name, sizeof(name));
        rf_decode__hex(scan->code.value, value, sizeof(value));
        snprintf(text, sizeof(text), "RF %u.%03u MHz: %s %ub %s", (unsigned)(scan->burst_khz / 1000u),
                 (unsigned)(scan->burst_khz % 1000u), name, scan->code.bits, value);
    } else {
        snprintf(text, sizeof(text), "RF %u.%03u MHz: signal, %u pulses", (unsigned)(scan->burst_khz / 1000u),
                 (unsigned)(scan->burst_khz % 1000u), (unsigned)scan->pulse_count);
    }
    (void)notification__push(text, RF_APP_NOTIFY_MS);
    scan->told_ms = now;
    scan->told_khz = scan->burst_khz;
    scan->told_code = scan->have_code;
    scan->told_value = scan->code.value;
}

/* Each round sweeps every frequency, then captures the selected one's
 * pulses, until Back. It keeps going in the background, without drawing. */
static bruce_result_t rf_app__gui_view(rf_app_scan_t *scan) {
    int rows = rf_app__rows(display__height());
    rf_app__select(scan, scan->selected, rows);
    (void)input__flush();
    for (;;) {
        /* Everything queued while the radio worked, so touch doesn't lag. */
        bruce_input_event_t event;
        bruce_result_t input = input__read(&event, RF_APP_INPUT_MS);
        bool hidden = input == BRUCE_ERR_NOT_FOREGROUND;
        if (hidden) (void)runtime__delay(RF_APP_INPUT_MS); /* Leaves the foreground app time. */
        while (input == BRUCE_OK && !scan->exit) {
            rf_app__handle(scan, &event, rows);
            input = input__read(&event, 0);
        }
        if (scan->exit) return BRUCE_OK;
        bruce_result_t result = rf_app__sweep(scan);
        if (result != BRUCE_OK) return result;
        /* Follow moves only to a clearly stronger frequency: a strong remote
         * also shows on its neighbours, and capturing there doesn't decode. */
        size_t strongest = rf_app__strongest(scan);
        if (scan->follow && strongest < scan->count &&
            (scan->dbm[scan->selected] < RF_APP_SIGNAL_DBM ||
             scan->dbm[strongest] >= scan->dbm[scan->selected] + RF_APP_FOLLOW_DB)) {
            rf_app__select(scan, strongest, rows);
        }
        result = rf__capture(scan->module, scan->khz[scan->selected], RF_APP_RAW_PERIOD_US, scan->capture,
                             RF_APP_RAW_SAMPLES);
        if (result != BRUCE_OK) return result;
        bool burst = rf_app__take_burst(scan, scan->khz[scan->selected]);
        if (hidden && burst) rf_app__notify(scan);
        /* The list shows what's picked in it, not the live capture. */
        if (scan->list && burst) rf_app__show(scan, scan->list_selected);
        if (!hidden) rf_app__draw(scan);
    }
}

/* Holds a module and lists the frequencies it tunes; says why not on failure. */
static bruce_result_t rf_app__start(rf_app_scan_t *scan, const char *name, bool gui) {
    memset(scan, 0, sizeof(*scan));
    scan->follow = true;
    scan->zoom = 1;
    scan->fit = true; /* Each new burst is shown whole until you zoom or pan. */
    bruce_result_t result = rf_app__find(name, &scan->module, &scan->info);
    if (result == BRUCE_OK) result = rf__open(scan->module);
    if (result != BRUCE_OK) {
        const char *message = result == BRUCE_ERR_NOT_FOUND ? "No RF module found"
                              : result == BRUCE_ERR_BUSY    ? "The RF module is in use by another app"
                                                            : "Could not start the RF module";
        if (gui) (void)dialog__message(BRUCE_DIALOG_ERROR, "RF", message);
        else stdio__printf("rf: %s (%s)\n", message, result__to_string(result));
        return result;
    }
    /* Where it was left: following, or on the frequency picked (433.92 MHz at first). */
    scan->follow = app_config__get_bool("rf", "follow", true);
    uint32_t start_khz = (uint32_t)app_config__get_int("rf", "frequency_khz", 433920);
    for (size_t i = 0; i < RF_APP_FREQUENCY_COUNT; ++i) {
        if (!rf_app__tunes(&scan->info, RF_APP_FREQUENCIES_KHZ[i])) continue;
        if (RF_APP_FREQUENCIES_KHZ[i] == start_khz) scan->selected = scan->count;
        scan->khz[scan->count] = RF_APP_FREQUENCIES_KHZ[i];
        scan->peak[scan->count] = RF_APP_MIN_DBM;
        scan->count++;
    }
    return BRUCE_OK;
}

static bruce_result_t rf_app__finish(rf_app_scan_t *scan, bruce_result_t result, bool gui) {
    (void)rf__close(scan->module);
    memory__free(scan);
    if (result != BRUCE_OK) {
        if (gui) (void)dialog__message(BRUCE_DIALOG_ERROR, "RF", "The RF module stopped answering");
        else stdio__printf("rf: failed (%s)\n", result__to_string(result));
    }
    return result;
}

/* Waits for a burst on `khz` that decodes (or, after RF_APP_RAW_WAIT_MS,
 * any burst) and prints its code and pulses; `save` writes them to /BruceRF. */
static bruce_result_t rf_app__print_pulses(rf_app_scan_t *scan, uint32_t khz, bool save) {
    int round_ms = (int)(RF_APP_RAW_SAMPLES * RF_APP_RAW_PERIOD_US / 1000u);
    for (int waited = 0; waited < RF_APP_RAW_WAIT_MS && !scan->have_code; waited += round_ms) {
        bruce_result_t result = rf__capture(scan->module, khz, RF_APP_RAW_PERIOD_US, scan->capture, RF_APP_RAW_SAMPLES);
        if (result != BRUCE_OK) return result;
        (void)rf_app__take_burst(scan, khz);
    }
    if (!scan->have_burst) {
        stdio__printf("No signal on %u.%03u MHz\n", (unsigned)(khz / 1000u), (unsigned)(khz % 1000u));
        return BRUCE_OK;
    }
    if (scan->have_code) {
        char name[16], value[20];
        rf_decode__name(scan->code.protocol, name, sizeof(name));
        rf_decode__hex(scan->code.value, value, sizeof(value));
        stdio__printf("%s (RCSwitch %d), %u bits, 0x%s, pulse %lu us\n", name, scan->code.protocol, scan->code.bits,
                      value, (unsigned long)scan->code.pulse_us);
    } else {
        stdio__printf("No known protocol\n");
    }
    stdio__printf("%u.%03u MHz, %u pulses (us, + on, - off):\n", (unsigned)(khz / 1000u), (unsigned)(khz % 1000u),
                  (unsigned)scan->pulse_count);
    for (size_t i = 0; i < scan->pulse_count; ++i) {
        stdio__printf("%ld%c", (long)scan->pulses[i], i + 1 < scan->pulse_count ? ' ' : '\n');
    }
    if (!save) return BRUCE_OK;
    char path[64];
    bruce_result_t result = rf_app__save(scan, path, sizeof(path));
    if (result == BRUCE_OK) stdio__printf("Saved %s\n", path);
    else stdio__printf("rf: saving failed (%s)\n", result__to_string(result));
    return result;
}

/* The scan with pulses on screen; in a terminal, one sweep (`pulses` false)
 * or one burst's pulses on `mhz` (like "433.92"; NULL for the one last picked). */
static bruce_result_t rf_app__run(const char *name, bool pulses, const char *mhz, bool save, bool gui) {
    rf_app_scan_t *scan = memory__calloc(1, sizeof(*scan));
    if (scan == NULL) return BRUCE_ERR_NO_MEMORY;
    bruce_result_t result = rf_app__start(scan, name, gui);
    if (result != BRUCE_OK) {
        memory__free(scan);
        return result;
    }
    uint32_t khz = 0;
    if (mhz != NULL) {
        char *end = NULL;
        double value = strtod(mhz, &end);
        if (end == mhz || *end != '\0' || value <= 0) return rf_app__finish(scan, BRUCE_ERR_INVALID_ARGUMENT, gui);
        khz = (uint32_t)(value * 1000.0 + 0.5);
        for (size_t i = 0; i < scan->count; ++i) {
            if (scan->khz[i] == khz) {
                scan->selected = i;
                scan->follow = false;
            }
        }
    }
    if (scan->count == 0) {
        result = BRUCE_ERR_UNSUPPORTED;
    } else if (gui) {
        result = rf_app__gui_view(scan);
    } else if (pulses) {
        result = rf_app__print_pulses(scan, khz != 0 ? khz : scan->khz[scan->selected], save);
    } else {
        result = rf_app__sweep(scan);
        for (size_t i = 0; result == BRUCE_OK && i < scan->count; ++i) {
            stdio__printf("%3u.%03u MHz  %4d dBm\n", (unsigned)(scan->khz[i] / 1000u),
                          (unsigned)(scan->khz[i] % 1000u), scan->dbm[i]);
        }
    }
    return rf_app__finish(scan, result, gui);
}

static void rf_app__list(void) {
    size_t count = rf__count();
    if (count == 0) stdio__printf("No RF modules\n");
    for (size_t i = 0; i < count; ++i) {
        bruce_rf_module_t info;
        if (rf__info(i, &info) != BRUCE_OK) continue;
        stdio__printf("%s: %s%s,", info.name, info.chip, info.in_use ? " (in use)" : "");
        for (uint8_t b = 0; b < info.band_count; ++b) {
            stdio__printf(" %u-%u MHz", (unsigned)(info.bands[b].min_khz / 1000u),
                          (unsigned)(info.bands[b].max_khz / 1000u));
        }
        stdio__printf("\n");
    }
}

/* The launcher's RF entry runs "rf scan" (embedded_resources/json/launcher.json). */
int rf_app_main(int argc, char **argv) {
    ArgParser *root = ap_new_parser();
    if (root == NULL) return BRUCE_ERR_NO_MEMORY;
    ap_set_helptext(root, "Use sub-GHz radio modules (SX1262, CC1101).");
    ArgParser *scan = ap_new_cmd(root, "scan");
    ArgParser *raw = ap_new_cmd(root, "raw");
    ArgParser *list = ap_new_cmd(root, "list");
    ap_set_helptext(scan, "Measure common sub-GHz frequencies; on screen, with the pulses of the strongest.");
    ap_add_optional_arg(scan, "module", "Module name (default: the first free one)");
    ap_set_helptext(raw, "Decode a remote's signal on one frequency and show its pulses.");
    ap_add_flag(raw, "save");
    ap_set_opt_help(raw, "save", "Save it as a .sub file in /BruceRF");
    ap_add_optional_arg(raw, "frequency", "Frequency in MHz (default: the one last picked, at first 433.92)");
    ap_add_optional_arg(raw, "module", "Module name (default: the first free one)");
    ap_set_helptext(list, "List the RF modules.");
    if (!ap_parse(root, argc, argv)) {
        ap_status_t status = ap_get_status(root);
        if (status != AP_STATUS_HELP && status != AP_STATUS_VERSION) {
            ap_print_help(ap_get_cmd_parser(root) != NULL ? ap_get_cmd_parser(root) : root);
        }
        ap_free(root);
        return status == AP_STATUS_HELP || status == AP_STATUS_VERSION ? BRUCE_OK
               : status == AP_STATUS_NO_MEMORY                       ? BRUCE_ERR_NO_MEMORY
                                                                     : BRUCE_ERR_INVALID_ARGUMENT;
    }
    ArgParser *command = ap_get_cmd_parser(root);
    bool gui = runtime__is_gui_requested();
    if (command == list || (command == NULL && !gui)) {
        rf_app__list();
        ap_free(root);
        return BRUCE_OK;
    }
    char name[BRUCE_RF_NAME_MAX] = {0}, mhz[16] = {0};
    const char *module = command != NULL ? ap_get_arg(command, "module") : NULL;
    const char *frequency = command == raw ? ap_get_arg(raw, "frequency") : NULL;
    if (module != NULL) snprintf(name, sizeof(name), "%s", module);
    if (frequency != NULL) snprintf(mhz, sizeof(mhz), "%s", frequency);
    bool save = command == raw && ap_found(raw, "save");
    ap_free(root);
    return rf_app__run(module != NULL ? name : NULL, command == raw, frequency != NULL ? mhz : NULL, save, gui);
}
