#include "rf_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "args.h"
#include "core_sdk/config.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/input.h"
#include "core_sdk/result.h"
#include "core_sdk/rf.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"

#define RF_APP_TITLE_H 12
#define RF_APP_FOOTER_H 12
#define RF_APP_ROW_H 10
#define RF_APP_CHAR_W 6
#define RF_APP_MIN_DBM (-110)
#define RF_APP_MAX_DBM (-30)
#define RF_APP_SIGNAL_DBM (-80) /* Weaker than this is noise. */
#define RF_APP_PEAK_DECAY 2     /* dB a peak falls each sweep. */
#define RF_APP_HIDDEN_DELAY_MS 100
#define RF_APP_INPUT_MS 20 /* Between sweeps. */
/* Raw signal: 2048 readings 50 us apart, about 100 ms of a remote's pulses. */
#define RF_APP_RAW_PERIOD_US 50u
#define RF_APP_RAW_SAMPLES 2048u
#define RF_APP_RAW_RISE_DB 15 /* A burst stands this far above the noise. */
#define RF_APP_RAW_ZOOM_MAX 16 /* Readings per pixel. */
#define RF_APP_RAW_PULSES 256
#define RF_APP_RAW_WAIT_MS 10000 /* For a signal, in a terminal. */

/* Where sub-GHz remotes, sensors and doorbells usually send. */
static const uint32_t RF_APP_FREQUENCIES_KHZ[] = {
    300000, 303875, 304250, 310000, 315000, 318000, 390000, 418000,
    433075, 433920, 434420, 434775, 438900, 868350, 915000,
};
#define RF_APP_FREQUENCY_COUNT (sizeof(RF_APP_FREQUENCIES_KHZ) / sizeof(RF_APP_FREQUENCIES_KHZ[0]))

typedef struct {
    size_t module;
    bruce_rf_module_t info;
    uint32_t khz[RF_APP_FREQUENCY_COUNT];
    int16_t dbm[RF_APP_FREQUENCY_COUNT];
    int16_t peak[RF_APP_FREQUENCY_COUNT];
    size_t count;
    size_t first_row; /* Scrolled down to, when the rows don't fit. */
} rf_app_scan_t;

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

static int rf_app__bar_width(int16_t dbm, int width) {
    if (dbm <= RF_APP_MIN_DBM) return 0;
    if (dbm >= RF_APP_MAX_DBM) return width;
    return (dbm - RF_APP_MIN_DBM) * width / (RF_APP_MAX_DBM - RF_APP_MIN_DBM);
}

static void rf_app__draw(const rf_app_scan_t *scan) {
    uint16_t background = config__get_color_background();
    uint16_t primary = config__get_color_primary();
    uint16_t text = config__get_color_text();
    int width = display__width();
    int height = display__height();
    if (display__begin_frame() != BRUCE_OK) return;
    (void)display__fill_screen(background);
    (void)display__set_text_size(1);
    (void)display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
    (void)display__fill_rect(0, 0, (int16_t)width, RF_APP_TITLE_H, primary);
    (void)display__set_text_color(background);
    (void)display__set_cursor(2, 2);
    char line[48];
    snprintf(line, sizeof(line), "RF scan  %s", scan->info.chip);
    (void)display__print(line);

    size_t strongest = scan->count;
    for (size_t i = 0; i < scan->count; ++i) {
        if (scan->dbm[i] >= RF_APP_SIGNAL_DBM && (strongest == scan->count || scan->dbm[i] > scan->dbm[strongest])) {
            strongest = i;
        }
    }

    int label_w = 8 * RF_APP_CHAR_W; /* "433.920 " */
    int value_w = 5 * RF_APP_CHAR_W; /* " -110" */
    int bar_x = 2 + label_w;
    int bar_w = width - bar_x - value_w - 2;
    int rows = (height - RF_APP_TITLE_H - RF_APP_FOOTER_H) / RF_APP_ROW_H;
    for (int row = 0; row < rows && scan->first_row + (size_t)row < scan->count; ++row) {
        size_t i = scan->first_row + (size_t)row;
        int y = RF_APP_TITLE_H + 2 + row * RF_APP_ROW_H;
        (void)display__set_text_color(text);
        (void)display__set_cursor(2, (int16_t)(y + 1));
        snprintf(line, sizeof(line), "%3u.%03u", (unsigned)(scan->khz[i] / 1000u), (unsigned)(scan->khz[i] % 1000u));
        (void)display__print(line);
        (void)display__draw_rect((int16_t)bar_x, (int16_t)y, (int16_t)bar_w, RF_APP_ROW_H - 2, primary);
        int filled = rf_app__bar_width(scan->dbm[i], bar_w);
        if (filled > 0) (void)display__fill_rect((int16_t)bar_x, (int16_t)y, (int16_t)filled, RF_APP_ROW_H - 2, primary);
        int peak = rf_app__bar_width(scan->peak[i], bar_w);
        if (peak > 0) (void)display__fill_rect((int16_t)(bar_x + peak - 1), (int16_t)y, 2, RF_APP_ROW_H - 2, text);
        snprintf(line, sizeof(line), "%5d", scan->dbm[i]);
        (void)display__set_cursor((int16_t)(width - value_w - 2), (int16_t)(y + 1));
        (void)display__print(line);
    }

    (void)display__set_text_color(text);
    (void)display__set_cursor(2, (int16_t)(height - RF_APP_FOOTER_H + 2));
    if (strongest < scan->count) {
        snprintf(line, sizeof(line), "Signal %u.%03u MHz %d dBm", (unsigned)(scan->khz[strongest] / 1000u),
                 (unsigned)(scan->khz[strongest] % 1000u), scan->dbm[strongest]);
    } else {
        snprintf(line, sizeof(line), "No signal   Back: exit");
    }
    (void)display__print(line);
    (void)display__present();
}

static bool rf_app__is_back(const bruce_input_event_t *event) {
    bool key = event->type == BRUCE_INPUT_KEY && event->value != event->code;
    return (event->code == BRUCE_INPUT_CODE_BACK && (key || event->type != BRUCE_INPUT_KEY)) ||
           event->code == BRUCE_INPUT_CODE_BUTTON_B;
}

/* Sweeps until Back, drawing after each sweep. */
static bruce_result_t rf_app__scan_gui(rf_app_scan_t *scan) {
    int rows = (display__height() - RF_APP_TITLE_H - RF_APP_FOOTER_H) / RF_APP_ROW_H;
    size_t last_first = scan->count > (size_t)rows ? scan->count - (size_t)rows : 0;
    (void)input__flush();
    for (;;) {
        bruce_input_event_t event;
        bruce_result_t input = input__read(&event, RF_APP_INPUT_MS);
        if (input == BRUCE_ERR_NOT_FOREGROUND) {
            (void)runtime__delay(RF_APP_HIDDEN_DELAY_MS);
            continue;
        }
        if (input == BRUCE_OK && event.action == BRUCE_INPUT_PRESS) {
            if (rf_app__is_back(&event)) return BRUCE_OK;
            bool key = event.type != BRUCE_INPUT_KEY || event.value != event.code;
            if (key && (event.code == BRUCE_INPUT_CODE_UP || event.code == BRUCE_INPUT_CODE_PREV) && scan->first_row > 0) {
                scan->first_row--;
            } else if (key && (event.code == BRUCE_INPUT_CODE_DOWN || event.code == BRUCE_INPUT_CODE_NEXT) &&
                       scan->first_row < last_first) {
                scan->first_row++;
            }
        }
        bruce_result_t result = rf_app__sweep(scan);
        if (result != BRUCE_OK) return result;
        rf_app__draw(scan);
    }
}

/* Holds a module and lists the frequencies it tunes; says why not on failure. */
static bruce_result_t rf_app__start(rf_app_scan_t *scan, const char *name, bool gui, const char *title) {
    memset(scan, 0, sizeof(*scan));
    bruce_result_t result = rf_app__find(name, &scan->module, &scan->info);
    if (result == BRUCE_OK) result = rf__open(scan->module);
    if (result != BRUCE_OK) {
        const char *message = result == BRUCE_ERR_NOT_FOUND ? "No RF module found"
                              : result == BRUCE_ERR_BUSY    ? "The RF module is in use by another app"
                                                            : "Could not start the RF module";
        if (gui) (void)dialog__message(BRUCE_DIALOG_ERROR, title, message);
        else stdio__printf("rf: %s (%s)\n", message, result__to_string(result));
        return result;
    }
    for (size_t i = 0; i < RF_APP_FREQUENCY_COUNT; ++i) {
        if (!rf_app__tunes(&scan->info, RF_APP_FREQUENCIES_KHZ[i])) continue;
        scan->khz[scan->count] = RF_APP_FREQUENCIES_KHZ[i];
        scan->peak[scan->count] = RF_APP_MIN_DBM;
        scan->count++;
    }
    return BRUCE_OK;
}

static bruce_result_t rf_app__finish(rf_app_scan_t *scan, bruce_result_t result, bool gui, const char *title) {
    (void)rf__close(scan->module);
    if (result != BRUCE_OK) {
        if (gui) (void)dialog__message(BRUCE_DIALOG_ERROR, title, "The RF module stopped answering");
        else stdio__printf("rf: %s failed (%s)\n", title, result__to_string(result));
    }
    return result;
}

static rf_app_scan_t s_scan; /* Off the stack. */

static bruce_result_t rf_app__scan(const char *name, bool gui) {
    rf_app_scan_t *scan = &s_scan;
    bruce_result_t result = rf_app__start(scan, name, gui, "RF scan");
    if (result != BRUCE_OK) return result;
    if (gui) {
        result = rf_app__scan_gui(scan);
    } else {
        result = rf_app__sweep(scan);
        for (size_t i = 0; result == BRUCE_OK && i < scan->count; ++i) {
            stdio__printf("%3u.%03u MHz  %4d dBm\n", (unsigned)(scan->khz[i] / 1000u),
                          (unsigned)(scan->khz[i] % 1000u), scan->dbm[i]);
        }
    }
    return rf_app__finish(scan, result, gui, "RF scan");
}

/* ---- Raw signal ------------------------------------------------------------ */

/* What a capture holds: the noise floor, the strongest reading and the level
 * between them that tells on from off. */
typedef struct {
    int floor;
    int peak;
    int threshold;
    bool signal;
    size_t first; /* The first reading over the threshold. */
} rf_app_levels_t;

static int8_t s_capture[RF_APP_RAW_SAMPLES];
static int8_t s_burst[RF_APP_RAW_SAMPLES]; /* The last capture with a signal, on screen. */
static int32_t s_pulses[RF_APP_RAW_PULSES];

static rf_app_levels_t rf_app__levels(const int8_t *dbm, size_t count) {
    static uint16_t histogram[128];
    memset(histogram, 0, sizeof(histogram));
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
    levels.signal = levels.peak - levels.floor >= RF_APP_RAW_RISE_DB;
    levels.threshold = levels.floor + (levels.peak - levels.floor) / 2;
    for (size_t i = 0; i < count; ++i) {
        if (dbm[i] >= levels.threshold) {
            levels.first = i;
            break;
        }
    }
    return levels;
}

/* On and off times in us, on positive and off negative (as a .sub file's
 * RAW_Data), from the first on to the last. */
static size_t rf_app__pulses(const int8_t *dbm, size_t count, const rf_app_levels_t *levels, int32_t *out, size_t max) {
    size_t n = 0, last_on = levels->first;
    for (size_t i = levels->first; i < count; ++i) {
        if (dbm[i] >= levels->threshold) last_on = i;
    }
    size_t run_start = levels->first;
    bool on = true;
    for (size_t i = levels->first + 1; i <= last_on + 1 && n < max; ++i) {
        bool now = i <= last_on && dbm[i] >= levels->threshold;
        if (now == on && i <= last_on) continue;
        int32_t us = (int32_t)((i - run_start) * RF_APP_RAW_PERIOD_US);
        out[n++] = on ? us : -us;
        run_start = i;
        on = now;
    }
    return n;
}

static void rf_app__raw_draw(uint32_t khz, int zoom, bool have_burst) {
    uint16_t background = config__get_color_background();
    uint16_t primary = config__get_color_primary();
    uint16_t text = config__get_color_text();
    int width = display__width();
    int height = display__height();
    if (display__begin_frame() != BRUCE_OK) return;
    (void)display__fill_screen(background);
    (void)display__set_text_size(1);
    (void)display__set_text_bg_color(BRUCE_COLOR_TRANSPARENT);
    (void)display__fill_rect(0, 0, (int16_t)width, RF_APP_TITLE_H, primary);
    (void)display__set_text_color(background);
    (void)display__set_cursor(2, 2);
    char line[64];
    snprintf(line, sizeof(line), "RF raw  %u.%03u MHz  %d us/px", (unsigned)(khz / 1000u), (unsigned)(khz % 1000u),
             zoom * (int)RF_APP_RAW_PERIOD_US);
    (void)display__print(line);

    int top = RF_APP_TITLE_H + 2;
    int bottom = height - 2 * RF_APP_FOOTER_H;
    int trace_h = (bottom - top) * 2 / 3; /* Signal strength above, on/off below. */
    int wave_high = top + trace_h + 4, wave_low = bottom - 2;
    (void)display__set_text_color(text);
    if (have_burst) {
        rf_app_levels_t levels = rf_app__levels(s_burst, RF_APP_RAW_SAMPLES);
        size_t from = levels.first > (size_t)(4 * zoom) ? levels.first - (size_t)(4 * zoom) : 0;
        int threshold_y = top + trace_h - rf_app__bar_width((int16_t)levels.threshold, trace_h);
        int previous_y = -1;
        for (int x = 0; x < width; ++x) {
            size_t i = from + (size_t)x * (size_t)zoom;
            if (i >= RF_APP_RAW_SAMPLES) break;
            int strongest = -128;
            for (int k = 0; k < zoom && i + (size_t)k < RF_APP_RAW_SAMPLES; ++k) {
                if (s_burst[i + (size_t)k] > strongest) strongest = s_burst[i + (size_t)k];
            }
            int h = rf_app__bar_width((int16_t)strongest, trace_h);
            if (h > 0) (void)display__fill_rect((int16_t)x, (int16_t)(top + trace_h - h), 1, (int16_t)h, primary);
            if (x % 4 == 0) (void)display__fill_rect((int16_t)x, (int16_t)threshold_y, 2, 1, text);
            int y = strongest >= levels.threshold ? wave_high : wave_low;
            if (previous_y >= 0 && y != previous_y) (void)display__draw_line((int16_t)x, (int16_t)wave_high, (int16_t)x, (int16_t)wave_low, text);
            (void)display__fill_rect((int16_t)x, (int16_t)y, 1, 1, text);
            previous_y = y;
        }
        size_t count = rf_app__pulses(s_burst, RF_APP_RAW_SAMPLES, &levels, s_pulses, RF_APP_RAW_PULSES);
        int32_t shortest = 0;
        for (size_t i = 0; i < count; ++i) {
            int32_t us = abs(s_pulses[i]);
            if (shortest == 0 || us < shortest) shortest = us;
        }
        snprintf(line, sizeof(line), "%u pulses  min %ld us  peak %d dBm", (unsigned)count, (long)shortest, levels.peak);
    } else {
        snprintf(line, sizeof(line), "Waiting for a signal...");
    }
    (void)display__set_cursor(2, (int16_t)(height - 2 * RF_APP_FOOTER_H + 2));
    (void)display__print(line);
    (void)display__set_cursor(2, (int16_t)(height - RF_APP_FOOTER_H + 2));
    (void)display__print("<> freq  ^v zoom  Back: exit");
    (void)display__present();
}

/* Captures until Back, drawing each burst that stands out of the noise. */
static bruce_result_t rf_app__raw_gui(rf_app_scan_t *scan, size_t frequency) {
    int zoom = 4;
    bool have_burst = false, redraw = true;
    (void)input__flush();
    for (;;) {
        bruce_input_event_t event;
        bruce_result_t input = input__read(&event, RF_APP_INPUT_MS);
        if (input == BRUCE_ERR_NOT_FOREGROUND) {
            (void)runtime__delay(RF_APP_HIDDEN_DELAY_MS);
            redraw = true;
            continue;
        }
        if (input == BRUCE_OK && event.action == BRUCE_INPUT_PRESS) {
            if (rf_app__is_back(&event)) return BRUCE_OK;
            bool key = event.type != BRUCE_INPUT_KEY || event.value != event.code;
            if (key && (event.code == BRUCE_INPUT_CODE_RIGHT || event.code == BRUCE_INPUT_CODE_NEXT)) {
                frequency = (frequency + 1) % scan->count;
                have_burst = false;
                redraw = true;
            } else if (key && (event.code == BRUCE_INPUT_CODE_LEFT || event.code == BRUCE_INPUT_CODE_PREV)) {
                frequency = (frequency + scan->count - 1) % scan->count;
                have_burst = false;
                redraw = true;
            } else if (key && event.code == BRUCE_INPUT_CODE_UP && zoom > 1) {
                zoom /= 2;
                redraw = true;
            } else if (key && event.code == BRUCE_INPUT_CODE_DOWN && zoom < RF_APP_RAW_ZOOM_MAX) {
                zoom *= 2;
                redraw = true;
            }
        }
        bruce_result_t result = rf__capture(scan->module, scan->khz[frequency], RF_APP_RAW_PERIOD_US, s_capture, RF_APP_RAW_SAMPLES);
        if (result != BRUCE_OK) return result;
        if (rf_app__levels(s_capture, RF_APP_RAW_SAMPLES).signal) {
            memcpy(s_burst, s_capture, sizeof(s_burst));
            have_burst = true;
            redraw = true;
        }
        if (redraw) rf_app__raw_draw(scan->khz[frequency], zoom, have_burst);
        redraw = false;
    }
}

/* Waits for a burst on `khz` and prints its pulses. */
static bruce_result_t rf_app__raw_print(rf_app_scan_t *scan, uint32_t khz) {
    for (int waited = 0; waited < RF_APP_RAW_WAIT_MS; waited += (int)(RF_APP_RAW_SAMPLES * RF_APP_RAW_PERIOD_US / 1000u)) {
        bruce_result_t result = rf__capture(scan->module, khz, RF_APP_RAW_PERIOD_US, s_capture, RF_APP_RAW_SAMPLES);
        if (result != BRUCE_OK) return result;
        rf_app_levels_t levels = rf_app__levels(s_capture, RF_APP_RAW_SAMPLES);
        if (!levels.signal) continue;
        size_t count = rf_app__pulses(s_capture, RF_APP_RAW_SAMPLES, &levels, s_pulses, RF_APP_RAW_PULSES);
        stdio__printf("%u.%03u MHz, peak %d dBm, noise %d dBm, %u pulses (us, + on, - off):\n", (unsigned)(khz / 1000u),
                      (unsigned)(khz % 1000u), levels.peak, levels.floor, (unsigned)count);
        for (size_t i = 0; i < count; ++i) stdio__printf("%ld%c", (long)s_pulses[i], i + 1 < count ? ' ' : '\n');
        return BRUCE_OK;
    }
    stdio__printf("No signal on %u.%03u MHz\n", (unsigned)(khz / 1000u), (unsigned)(khz % 1000u));
    return BRUCE_OK;
}

/* `mhz` like "433.92"; NULL for 433.92 MHz, or the first frequency the module tunes. */
static bruce_result_t rf_app__raw(const char *name, const char *mhz, bool gui) {
    rf_app_scan_t *scan = &s_scan;
    bruce_result_t result = rf_app__start(scan, name, gui, "RF raw");
    if (result != BRUCE_OK) return result;
    uint32_t khz = 0;
    if (mhz != NULL) {
        char *end = NULL;
        double value = strtod(mhz, &end);
        if (end == mhz || *end != '\0' || value <= 0) return rf_app__finish(scan, BRUCE_ERR_INVALID_ARGUMENT, gui, "RF raw");
        khz = (uint32_t)(value * 1000.0 + 0.5);
    }
    size_t frequency = 0;
    for (size_t i = 0; i < scan->count; ++i) {
        if (scan->khz[i] == (khz != 0 ? khz : 433920u)) frequency = i;
    }
    if (gui && scan->count > 0) result = rf_app__raw_gui(scan, frequency);
    else if (!gui) result = rf_app__raw_print(scan, khz != 0 ? khz : scan->khz[frequency]);
    return rf_app__finish(scan, result, gui, "RF raw");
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

static int rf_app__gui(void) {
    static const bruce_dialog_choice_t choices[] = {
        {.label = "Scan",       .value = "scan"},
        {.label = "Raw signal", .value = "raw" },
        {.label = "Exit",       .value = "exit"},
    };
    for (;;) {
        size_t selected = 0;
        bruce_result_t result =
            dialog__choice_launcher("RF", NULL, choices, sizeof(choices) / sizeof(choices[0]), &selected);
        if (result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && selected == 2)) return 0;
        if (result != BRUCE_OK) return result;
        if (selected == 0) (void)rf_app__scan(NULL, true);
        else (void)rf_app__raw(NULL, NULL, true);
    }
}

/* The launcher's RF submenu runs "rf scan" and "rf raw" (embedded_resources/json/launcher.json). */
int rf_app_main(int argc, char **argv) {
    ArgParser *root = ap_new_parser();
    if (root == NULL) return BRUCE_ERR_NO_MEMORY;
    ap_set_helptext(root, "Use sub-GHz radio modules (SX1262, CC1101).");
    ArgParser *scan = ap_new_cmd(root, "scan");
    ArgParser *raw = ap_new_cmd(root, "raw");
    ArgParser *list = ap_new_cmd(root, "list");
    ap_set_helptext(scan, "Measure the signal on common sub-GHz frequencies.");
    ap_add_optional_arg(scan, "module", "Module name (default: the first free one)");
    ap_set_helptext(raw, "Show a remote's on/off pulses on one frequency.");
    ap_add_optional_arg(raw, "frequency", "Frequency in MHz (default 433.92)");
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
    int result = BRUCE_OK;
    if (command == scan) {
        char name[BRUCE_RF_NAME_MAX] = {0};
        const char *module = ap_get_arg(scan, "module");
        if (module != NULL) snprintf(name, sizeof(name), "%s", module);
        ap_free(root);
        return rf_app__scan(module != NULL ? name : NULL, gui);
    }
    if (command == raw) {
        char name[BRUCE_RF_NAME_MAX] = {0}, mhz[16] = {0};
        const char *module = ap_get_arg(raw, "module");
        const char *frequency = ap_get_arg(raw, "frequency");
        if (module != NULL) snprintf(name, sizeof(name), "%s", module);
        if (frequency != NULL) snprintf(mhz, sizeof(mhz), "%s", frequency);
        ap_free(root);
        return rf_app__raw(module != NULL ? name : NULL, frequency != NULL ? mhz : NULL, gui);
    }
    if (command == list || !gui) rf_app__list();
    else result = rf_app__gui();
    ap_free(root);
    return result;
}
