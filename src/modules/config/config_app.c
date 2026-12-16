#include "config_app.h"

#include "args.h"
#include "core_sdk/audio.h"
#include "core_sdk/cellular.h"
#include "core_sdk/clipboard.h"
#include "core_sdk/clock.h"
#include "core_sdk/config.h"
#include "core_sdk/device.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/input.h"
#include "core_sdk/memory.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/usb.h"
#include "sdkconfig.h"
#include "theme_presets.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Standard UTC offsets, ascending. Covers every whole-, half-, and
 * quarter-hour offset actually in use so the timezone picker below can be a
 * plain list instead of free-text entry. */
static const float config_app__timezone_offsets[] = {
    -12.0f, -11.0f, -10.0f, -9.5f, -9.0f, -8.0f, -7.0f, -6.0f, -5.0f, -4.5f, -4.0f,
    -3.5f,  -3.0f,  -2.0f,  -1.0f, 0.0f,  1.0f,  2.0f,  3.0f,  3.5f,  4.0f,  4.5f,
    5.0f,   5.5f,   5.75f,  6.0f,  6.5f,  7.0f,  8.0f,  8.75f, 9.0f,  9.5f,  10.0f,
    10.5f,  11.0f,  12.0f,  12.75f, 13.0f, 14.0f,
};
#define CONFIG_APP__TIMEZONE_OFFSET_COUNT \
    (sizeof(config_app__timezone_offsets) / sizeof(config_app__timezone_offsets[0]))

static void config_app__format_utc_offset(float offset, char *out, size_t out_size) {
    char sign = offset < 0.0f ? '-' : '+';
    float abs_offset = offset < 0.0f ? -offset : offset;
    int hours = (int)abs_offset;
    int minutes = (int)((abs_offset - (float)hours) * 60.0f + 0.5f);
    snprintf(out, out_size, "UTC%c%02d:%02d", sign, hours, minutes);
}

static int config_app__show_clock(void) {
    bool automatic = config__get_time_automatic_update_via_ntp();
    bool dst = config__get_time_dst();
    bool format24 = config__get_time_clock24hr();
    float timezone = config__get_time_timezone();
    bruce_clock_datetime_t now;
    bruce_result_t clock_result = clock__get_local(&now);
    if (clock_result == BRUCE_OK) {
        stdio__printf(
            "Local time: %04u-%02u-%02u %02u:%02u:%02u\n",
            now.year,
            now.month,
            now.day,
            now.hour,
            now.minute,
            now.second
        );
    } else stdio__printf("Local time: not set\n");
    stdio__printf("NTP: %s (%s)\n", automatic ? "automatic" : "manual", clock__get_ntp_server());
    stdio__printf(
        "Timezone: UTC%+.2f\nDST: %s\nFormat: %s\n",
        timezone,
        dst ? "on" : "off",
        format24 ? "24-hour" : "12-hour"
    );
    return BRUCE_OK;
}

static bool config_app__parse_datetime(const char *date, const char *time, bruce_clock_datetime_t *out) {
    unsigned int year, month, day, hour, minute, second;
    char extra;
    if (date == NULL || time == NULL || sscanf(date, "%u-%u-%u%c", &year, &month, &day, &extra) != 3 ||
        sscanf(time, "%u:%u:%u%c", &hour, &minute, &second, &extra) != 3)
        return false;
    *out = (bruce_clock_datetime_t){year, month, day, hour, minute, second};
    return true;
}

static bruce_result_t config_app__manual_dialog(void) {
    bruce_clock_datetime_t now = {2026, 1, 1, 0, 0, 0};
    (void)clock__get_local(&now);
    char initial_date[16], initial_time[16], date[16], time[16];
    snprintf(initial_date, sizeof(initial_date), "%04u-%02u-%02u", now.year, now.month, now.day);
    snprintf(initial_time, sizeof(initial_time), "%02u:%02u:%02u", now.hour, now.minute, now.second);
    if (dialog__text_input("Manual clock", "Date YYYY-MM-DD", initial_date, false, date, sizeof(date)) !=
            BRUCE_OK ||
        dialog__text_input("Manual clock", "Time HH:MM:SS", initial_time, false, time, sizeof(time)) !=
            BRUCE_OK) {
        return BRUCE_ERR_CANCELLED;
    }
    bruce_clock_datetime_t value;
    if (!config_app__parse_datetime(date, time, &value)) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t result = clock__set_local(&value);
    if (result == BRUCE_OK) (void)config__set_time_automatic_update_via_ntp(false);
    return result;
}

static int config_app__clock_gui(void) {
    for (;;) {
        bool automatic = config__get_time_automatic_update_via_ntp();
        bool dst = config__get_time_dst();
        bool format24 = config__get_time_clock24hr();
        float timezone = config__get_time_timezone();
        char ntp_label[40], timezone_label[40], dst_label[32], format_label[32];
        snprintf(ntp_label, sizeof(ntp_label), "Automatic NTP: %s", automatic ? "ON" : "OFF");
        snprintf(timezone_label, sizeof(timezone_label), "Timezone: UTC%+.2f", timezone);
        snprintf(dst_label, sizeof(dst_label), "Daylight savings: %s", dst ? "ON" : "OFF");
        snprintf(format_label, sizeof(format_label), "Clock format: %s", format24 ? "24-hour" : "12-hour");
        const bruce_dialog_choice_t choices[] = {
            {.label = "Sync from NTP now",          .value = "sync"     },
            {.label = ntp_label,                    .value = "automatic"},
            {.label = timezone_label,               .value = "timezone" },
            {.label = dst_label,                    .value = "dst"      },
            {.label = format_label,                 .value = "format"   },
            {.label = "Set date and time manually", .value = "manual"   },
            {.label = "Back",                       .value = "back"     },
        };
        size_t selected = 0;
        bruce_result_t result = dialog__choice_ex("System clock", NULL, choices, 7, &selected, BRUCE_DIALOG_WINDOW);
        if (result == BRUCE_ERR_CANCELLED) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        const char *action = choices[selected].value;
        if (strcmp(action, "back") == 0) return BRUCE_OK;
        if (strcmp(action, "sync") == 0) {
            result = clock__sync_ntp(10000);
            (void)dialog__message(
                result == BRUCE_OK ? BRUCE_DIALOG_SUCCESS : BRUCE_DIALOG_ERROR,
                "NTP sync",
                result == BRUCE_OK ? "Clock synchronized" : "Connect Wi-Fi and try again"
            );
        } else if (strcmp(action, "automatic") == 0) {
            (void)config__set_time_automatic_update_via_ntp(!automatic);
        } else if (strcmp(action, "timezone") == 0) {
            char tz_labels[CONFIG_APP__TIMEZONE_OFFSET_COUNT][16];
            bruce_dialog_choice_t tz_choices[CONFIG_APP__TIMEZONE_OFFSET_COUNT];
            size_t tz_selected = 0;
            float best_diff = fabsf(config_app__timezone_offsets[0] - timezone);
            for (size_t i = 0; i < CONFIG_APP__TIMEZONE_OFFSET_COUNT; i++) {
                config_app__format_utc_offset(config_app__timezone_offsets[i], tz_labels[i], sizeof(tz_labels[i]));
                tz_choices[i] = (bruce_dialog_choice_t){.label = tz_labels[i], .value = tz_labels[i]};
                float diff = fabsf(config_app__timezone_offsets[i] - timezone);
                if (diff < best_diff) {
                    best_diff = diff;
                    tz_selected = i;
                }
            }
            if (dialog__choice_ex(
                    "Timezone", NULL, tz_choices, CONFIG_APP__TIMEZONE_OFFSET_COUNT, &tz_selected,
                    BRUCE_DIALOG_WINDOW
                ) == BRUCE_OK)
                (void)config__set_time_timezone(config_app__timezone_offsets[tz_selected]);
        } else if (strcmp(action, "dst") == 0) {
            (void)config__set_time_dst(!dst);
        } else if (strcmp(action, "format") == 0) {
            (void)config__set_time_clock24hr(!format24);
        } else {
            result = config_app__manual_dialog();
            if (result != BRUCE_OK && result != BRUCE_ERR_CANCELLED)
                (void)dialog__message(BRUCE_DIALOG_ERROR, "Manual clock", "Invalid date or time");
        }
    }
}

static bool config_app__parse_on_off(const char *text, bool *out) {
    if (text == NULL) return false;
    if (strcmp(text, "on") == 0) *out = true;
    else if (strcmp(text, "off") == 0) *out = false;
    else return false;
    return true;
}

static int config_app__clock_cli(
    ArgParser *clock_parser, ArgParser *show, ArgParser *sync, ArgParser *ntp, ArgParser *timezone,
    ArgParser *dst, ArgParser *format, ArgParser *set
) {
    ArgParser *action = ap_get_cmd_parser(clock_parser);
    if (action == NULL || action == show) return config_app__show_clock();
    if (action == sync) {
        bruce_result_t result = clock__sync_ntp(10000);
        stdio__printf(
            result == BRUCE_OK ? "Clock synchronized\n" : "NTP synchronization failed: %d\n", result
        );
        return result;
    }
    if (action == ntp) {
        bool value;
        return config_app__parse_on_off(ap_get_arg(ntp, "state"), &value)
                   ? config__set_time_automatic_update_via_ntp(value)
                   : BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (action == timezone) {
        const char *offset = ap_get_arg(timezone, "offset");
        if (offset == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
        char *end = NULL;
        float value = strtof(offset, &end);
        if (end == offset || *end != '\0' || value < -12.0f || value > 14.0f)
            return BRUCE_ERR_INVALID_ARGUMENT;
        return config__set_time_timezone(value);
    }
    if (action == dst) {
        bool value;
        return config_app__parse_on_off(ap_get_arg(dst, "state"), &value) ? config__set_time_dst(value)
                                                                          : BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (action == format) {
        const char *value = ap_get_arg(format, "hours");
        if (value == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
        if (strcmp(value, "12") == 0) return config__set_time_clock24hr(false);
        if (strcmp(value, "24") == 0) return config__set_time_clock24hr(true);
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (action == set) {
        bruce_clock_datetime_t value;
        if (!config_app__parse_datetime(ap_get_arg(set, "date"), ap_get_arg(set, "time"), &value))
            return BRUCE_ERR_INVALID_ARGUMENT;
        bruce_result_t result = clock__set_local(&value);
        if (result == BRUCE_OK) (void)config__set_time_automatic_update_via_ntp(false);
        return result;
    }
    return BRUCE_ERR_INVALID_ARGUMENT;
}

/* Swaps the startup app at `from` with the one at `to` and persists the
 * whole list in one write, for the "up"/"down" CLI actions. */
static bruce_result_t config_app__startup_move(size_t from, size_t to) {
    const bruce_config_startup_apps_t *apps = config__get_startup_apps();
    if (apps == NULL || from >= apps->count || to >= apps->count) return BRUCE_ERR_INVALID_ARGUMENT;
    const char *order[BRUCE_CONFIG_STARTUP_APP_MAX_COUNT];
    for (size_t i = 0; i < apps->count; ++i) order[i] = apps->items[i];
    const char *swap = order[from];
    order[from] = order[to];
    order[to] = swap;
    return config__set_startup_apps(order, apps->count);
}

/* Finds `name` in the current startup list, moving it one slot toward
 * `direction` (-1 up, +1 down). Returns BRUCE_ERR_NOT_FOUND if `name` isn't
 * listed, or BRUCE_ERR_INVALID_ARGUMENT if it's already at that edge. */
static bruce_result_t config_app__startup_move_by_name(const char *name, int direction) {
    const bruce_config_startup_apps_t *apps = config__get_startup_apps();
    if (name == NULL || apps == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    size_t index = 0;
    while (index < apps->count && strcmp(apps->items[index], name) != 0) ++index;
    if (index == apps->count) return BRUCE_ERR_NOT_FOUND;
    if (direction < 0 && index == 0) return BRUCE_ERR_INVALID_ARGUMENT;
    if (direction > 0 && index + 1 >= apps->count) return BRUCE_ERR_INVALID_ARGUMENT;
    return config_app__startup_move(index, direction < 0 ? index - 1 : index + 1);
}

static int config_app__startup_cli(
    ArgParser *startup_parser, ArgParser *add, ArgParser *remove, ArgParser *up, ArgParser *down
) {
    ArgParser *action = ap_get_cmd_parser(startup_parser);
    if (action == NULL) {
        const bruce_config_startup_apps_t *apps = config__get_startup_apps();
        size_t count = apps != NULL ? apps->count : 0;
        for (size_t i = 0; i < count; ++i) stdio__printf("%u: %s\n", (unsigned)(i + 1), apps->items[i]);
        if (count == 0) stdio__printf("No startup apps configured\n");
        return BRUCE_OK;
    }
    if (action == add) return config__add_startup_app(ap_get_arg(add, "name"));
    if (action == remove) return config__remove_startup_app(ap_get_arg(remove, "name"));
    if (action == up) return config_app__startup_move_by_name(ap_get_arg(up, "name"), -1);
    if (action == down) return config_app__startup_move_by_name(ap_get_arg(down, "name"), 1);
    return BRUCE_ERR_INVALID_ARGUMENT;
}

/* "Instant boot" and "WiFi on startup" below aren't their own stored
 * settings -- each is really just whether one specific line is present in
 * the startup app list (see autostart.c), inverted for the boot-animation
 * case since removing it is what makes boot faster/"instant". Piggybacking
 * on the startup list this way means they show up (and can be reordered or
 * removed) in "Startup apps" too, rather than being a second, separate
 * source of truth that could drift out of sync with it. */
#define CONFIG_APP__BOOTANIMATION_STARTUP_CMD "BG=0 bootanimation"
#define CONFIG_APP__WIFI_STARTUP_CMD "wifi on"

static bool config_app__startup_has(const char *command) {
    const bruce_config_startup_apps_t *apps = config__get_startup_apps();
    if (apps == NULL) return false;
    for (size_t i = 0; i < apps->count; ++i) {
        if (strcmp(apps->items[i], command) == 0) return true;
    }
    return false;
}

static bool config_app__instant_boot_enabled(void) {
    return !config_app__startup_has(CONFIG_APP__BOOTANIMATION_STARTUP_CMD);
}

/* config__remove_startup_app()/config__add_startup_app() already no-op
 * (BRUCE_OK) when asked to add an entry that's already there, but
 * config__remove_startup_app() reports BRUCE_ERR_NOT_FOUND when it's
 * already gone -- treated as success here too, since from this toggle's
 * point of view "already in the requested state" isn't a failure. */
static bruce_result_t config_app__set_instant_boot(bool enabled) {
    bruce_result_t result = enabled ? config__remove_startup_app(CONFIG_APP__BOOTANIMATION_STARTUP_CMD)
                                     : config__add_startup_app(CONFIG_APP__BOOTANIMATION_STARTUP_CMD);
    return result == BRUCE_ERR_NOT_FOUND ? BRUCE_OK : result;
}

static int config_app__instant_boot_gui(void) {
    for (;;) {
        bool enabled = config_app__instant_boot_enabled();
        char label[40];
        snprintf(label, sizeof(label), "Instant boot: %s", enabled ? "ON" : "OFF");
        const bruce_dialog_choice_t choices[] = {
            {.label = label, .value = "toggle"},
            {.label = "Back", .value = "back"  },
        };
        size_t selected = 0;
        bruce_result_t result = dialog__choice_ex("Instant boot", NULL, choices, 2, &selected, BRUCE_DIALOG_WINDOW);
        if (result == BRUCE_ERR_CANCELLED) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (strcmp(choices[selected].value, "back") == 0) return BRUCE_OK;
        bruce_result_t set_result = config_app__set_instant_boot(!enabled);
        if (set_result != BRUCE_OK) return set_result;
    }
}

static int config_app__instant_boot_cli(ArgParser *instant_boot, ArgParser *toggle) {
    if (ap_get_cmd_parser(instant_boot) == toggle) return config_app__set_instant_boot(!config_app__instant_boot_enabled());
    const char *state = ap_get_arg(instant_boot, "state");
    if (state == NULL) {
        stdio__printf("Instant boot: %s\n", config_app__instant_boot_enabled() ? "on" : "off");
        return BRUCE_OK;
    }
    bool value;
    return config_app__parse_on_off(state, &value) ? config_app__set_instant_boot(value)
                                                    : BRUCE_ERR_INVALID_ARGUMENT;
}

static bool config_app__wifi_startup_enabled(void) { return config_app__startup_has(CONFIG_APP__WIFI_STARTUP_CMD); }

static bruce_result_t config_app__set_wifi_startup(bool enabled) {
    bruce_result_t result = enabled ? config__add_startup_app(CONFIG_APP__WIFI_STARTUP_CMD)
                                     : config__remove_startup_app(CONFIG_APP__WIFI_STARTUP_CMD);
    return result == BRUCE_ERR_NOT_FOUND ? BRUCE_OK : result;
}

static int config_app__wifi_startup_gui(void) {
    for (;;) {
        bool enabled = config_app__wifi_startup_enabled();
        char label[40];
        snprintf(label, sizeof(label), "WiFi on startup: %s", enabled ? "ON" : "OFF");
        const bruce_dialog_choice_t choices[] = {
            {.label = label, .value = "toggle"},
            {.label = "Back", .value = "back"  },
        };
        size_t selected = 0;
        bruce_result_t result = dialog__choice_ex("WiFi on startup", NULL, choices, 2, &selected, BRUCE_DIALOG_WINDOW);
        if (result == BRUCE_ERR_CANCELLED) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (strcmp(choices[selected].value, "back") == 0) return BRUCE_OK;
        bruce_result_t set_result = config_app__set_wifi_startup(!enabled);
        if (set_result != BRUCE_OK) return set_result;
    }
}

static int config_app__wifi_startup_cli(ArgParser *wifi_startup, ArgParser *toggle) {
    if (ap_get_cmd_parser(wifi_startup) == toggle) return config_app__set_wifi_startup(!config_app__wifi_startup_enabled());
    const char *state = ap_get_arg(wifi_startup, "state");
    if (state == NULL) {
        stdio__printf("WiFi on startup: %s\n", config_app__wifi_startup_enabled() ? "on" : "off");
        return BRUCE_OK;
    }
    bool value;
    return config_app__parse_on_off(state, &value) ? config_app__set_wifi_startup(value)
                                                    : BRUCE_ERR_INVALID_ARGUMENT;
}

/* Returns the index into `values` closest to `current`, for pre-selecting a choice dialog. */
static size_t config_app__closest_index(const int *values, size_t count, int current) {
    size_t best = 0;
    int best_diff = abs(values[0] - current);
    for (size_t i = 1; i < count; ++i) {
        int diff = abs(values[i] - current);
        if (diff < best_diff) {
            best_diff = diff;
            best = i;
        }
    }
    return best;
}

/* display__set_brightness() re-derives the percent it persists from the 0-255
 * byte value it was given, which truncates (e.g. 75% -> byte 191 -> back to
 * 74%). Re-apply the exact percent afterwards so the persisted setting
 * matches what was actually requested; the backlight itself is set to the
 * closest achievable byte value (display__set_brightness() also floors very
 * low nonzero requests so they stay visibly lit). */
static bruce_result_t config_app__set_brightness_percent(int percent) {
    bruce_result_t result = display__set_brightness((uint8_t)(percent * 255 / 100));
    if (result == BRUCE_OK) result = config__set_display_brightness(percent);
    return result;
}

/* Persists the rotation and, best-effort, applies it live via
 * display__set_rotation() so a GUI process doesn't need a reboot to see it.
 * Live apply can fail (e.g. no display context yet, mid-frame, or no display
 * subsystem at all when called from a headless CLI) without that being a
 * real error -- the persisted setting still took, it just won't show up
 * until the next display init. `out_live_applied`, if non-NULL, reports
 * whether the live change actually took effect. */
static bruce_result_t config_app__set_rotation(int turns, bool *out_live_applied) {
    bruce_result_t result = config__set_display_rotation(turns);
    bool live_applied = result == BRUCE_OK && display__set_rotation((uint8_t)turns) == BRUCE_OK;
    if (out_live_applied != NULL) *out_live_applied = live_applied;
    return result;
}

static int config_app__theme_gui(void);

/* E-paper: how often a full (black-white flash) refresh clears ghosting. */
static bruce_result_t config_app__full_refresh_gui(void) {
    static const int every[4] = {10, 30, 100, 0};
    static const char *const labels[5] = {
        "After 10 changes", "After 30 changes", "After 100 changes", "Never", "Refresh screen now"};
    bruce_dialog_choice_t choices[5];
    for (size_t i = 0; i < 5; ++i) choices[i] = (bruce_dialog_choice_t){.label = labels[i], .value = labels[i]};
    size_t selected = config_app__closest_index(every, 4, config__get_display_full_refresh_every());
    bruce_result_t result = dialog__choice_ex("Full refresh", NULL, choices, 5, &selected, BRUCE_DIALOG_WINDOW);
    if (result != BRUCE_OK) return result == BRUCE_ERR_CANCELLED ? BRUCE_OK : result;
    if (selected == 4) {
        display__full_refresh();
        return BRUCE_OK;
    }
    return config__set_display_full_refresh_every(every[selected]);
}

static const char *const s_dither_labels[BRUCE_DISPLAY_DITHER_COUNT] = {
    "Threshold", "Bayer 2x2", "Bayer 4x4", "Random noise", "Blue noise", "Atkinson"};
static const char *const s_dither_names[BRUCE_DISPLAY_DITHER_COUNT] = {
    "threshold", "bayer2", "bayer4", "noise", "blue-noise", "atkinson"};

/* E-paper: how grays and colors become black and white dots. */
static bruce_result_t config_app__dither_gui(void) {
    bruce_dialog_choice_t choices[BRUCE_DISPLAY_DITHER_COUNT];
    for (size_t i = 0; i < BRUCE_DISPLAY_DITHER_COUNT; ++i)
        choices[i] = (bruce_dialog_choice_t){.label = s_dither_labels[i], .value = s_dither_labels[i]};
    size_t selected = (size_t)config__get_display_dither();
    bruce_result_t result =
        dialog__choice_ex("Dithering", NULL, choices, BRUCE_DISPLAY_DITHER_COUNT, &selected, BRUCE_DIALOG_WINDOW);
    if (result != BRUCE_OK) return result == BRUCE_ERR_CANCELLED ? BRUCE_OK : result;
    return config__set_display_dither((int)selected);
}

static int config_app__display_gui(void) {
    /* 0% only on e-paper: it stays readable with the light off, an LCD doesn't. */
    static const int brightness_percents[6] = {100, 75, 50, 25, 1, 0};
    static const char *const brightness_labels[6] = {"100%", "75%", "50%", "25%", "1%", "0%"};
    size_t brightness_count = display__is_epaper() ? 6 : 5;
    static const int light_percents[5] = {100, 75, 50, 25, 0};
    static const char *const light_labels[5] = {"100%", "75%", "50%", "25%", "Off"};
    static const int sleep_seconds[6] = {30, 60, 120, 300, 600, 0};
    static const char *const sleep_labels[6] = {"30s", "1 min", "2 min", "5 min", "10 min", "Never"};
    static const int dim_seconds[5] = {10, 20, 30, 60, 0};
    static const char *const dim_labels[5] = {"10s", "20s", "30s", "60s", "Disabled"};
    static const char *const rotation_labels[4] = {
        "0 deg (portrait)",
        "90 deg (landscape)",
        "180 deg (portrait)",
        "270 deg (landscape)",
    };
    for (;;) {
        bool buffered = config__get_display_buffered_rendering();
        bool high_contrast = config__get_display_high_contrast();
        int brightness = config__get_display_brightness();
        int dim_timeout = config__get_display_dim_timeout();
        int rotation = config__get_display_rotation() & 3;
        char *brightness_label = memory__malloc(32);
        char *dim_label = memory__malloc(32);
        char *rotation_label = memory__malloc(48);
        char *buffered_label = memory__malloc(48);
        char *light_label = memory__malloc(32);
        char *sleep_label = memory__malloc(32);
        bruce_dialog_choice_t *choices = memory__calloc(12, sizeof(*choices));
        if (brightness_label == NULL || dim_label == NULL || rotation_label == NULL ||
            buffered_label == NULL || light_label == NULL || sleep_label == NULL || choices == NULL) {
            memory__free(sleep_label);
            memory__free(light_label);
            memory__free(brightness_label);
            memory__free(dim_label);
            memory__free(rotation_label);
            memory__free(buffered_label);
            memory__free(choices);
            return BRUCE_ERR_NO_MEMORY;
        }
        snprintf(brightness_label, 32, "Brightness: %d%%", brightness);
        if (dim_timeout > 0) snprintf(dim_label, 32, "Dim time: %ds", dim_timeout);
        else snprintf(dim_label, 32, "Dim time: Disabled");
        int sleep_timeout = config__get_display_sleep_timeout();
        if (sleep_timeout == 0) snprintf(sleep_label, 32, "Sleep time: Never");
        else if (sleep_timeout % 60 == 0) snprintf(sleep_label, 32, "Sleep time: %d min", sleep_timeout / 60);
        else snprintf(sleep_label, 32, "Sleep time: %ds", sleep_timeout);
        snprintf(rotation_label, 48, "Orientation: %s", rotation_labels[rotation]);
        snprintf(buffered_label, 48, "DMA Buf (64kB): %s", buffered ? "ON" : "OFF");
        int light = config__get_keyboard_light();
        if (light > 0) snprintf(light_label, 32, "Keyboard light: %d%%", light);
        else snprintf(light_label, 32, "Keyboard light: Off");
        char refresh_label[32];
        int refresh_every = config__get_display_full_refresh_every();
        if (refresh_every > 0) snprintf(refresh_label, sizeof(refresh_label), "Full refresh: %d", refresh_every);
        else snprintf(refresh_label, sizeof(refresh_label), "Full refresh: Never");
        char dither_label[32];
        int dither = config__get_display_dither();
        snprintf(dither_label, sizeof(dither_label), "Dithering: %s",
                 dither >= 0 && dither < BRUCE_DISPLAY_DITHER_COUNT ? s_dither_labels[dither] : "?");
        char scale_label[32];
        int ui_scale = config__get_display_ui_scale();
        snprintf(scale_label, sizeof(scale_label), "Text size: %dx", ui_scale);
        size_t count = 0;
        choices[count++] = (bruce_dialog_choice_t){.label = brightness_label, .value = "brightness"};
        choices[count++] = (bruce_dialog_choice_t){.label = dim_label, .value = "dim"};
        choices[count++] = (bruce_dialog_choice_t){.label = sleep_label, .value = "sleep"};
        choices[count++] = (bruce_dialog_choice_t){.label = rotation_label, .value = "rotation"};
        if (device__has_keyboard_light())
            choices[count++] = (bruce_dialog_choice_t){.label = light_label, .value = "keyboard_light"};
        choices[count++] = (bruce_dialog_choice_t){.label = scale_label, .value = "ui_scale"};
        choices[count++] = (bruce_dialog_choice_t){.label = "UI Color", .value = "ui_color"};
        choices[count++] = (bruce_dialog_choice_t){
            .label = high_contrast ? "High contrast: ON" : "High contrast: OFF", .value = "high_contrast"};
        if (display__is_epaper()) {
            choices[count++] = (bruce_dialog_choice_t){.label = refresh_label, .value = "full_refresh"};
            choices[count++] = (bruce_dialog_choice_t){.label = dither_label, .value = "dither"};
        }
        choices[count++] = (bruce_dialog_choice_t){.label = buffered_label, .value = "buffered"};
        choices[count++] = (bruce_dialog_choice_t){.label = "Back", .value = "back"};
        size_t selected = 0;
        bruce_result_t result = dialog__choice_ex("Display & UI", NULL, choices, count, &selected, BRUCE_DIALOG_WINDOW);
        const char *action = result == BRUCE_OK && selected < count ? choices[selected].value : "back";
        bool back = result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && strcmp(action, "back") == 0);
        bool reboot_notice = false;
        if (!back && result == BRUCE_OK) {
            if (strcmp(action, "brightness") == 0) {
                bruce_dialog_choice_t brightness_choices[6];
                for (size_t i = 0; i < brightness_count; ++i)
                    brightness_choices[i] =
                        (bruce_dialog_choice_t){.label = brightness_labels[i], .value = brightness_labels[i]};
                size_t brightness_selected =
                    config_app__closest_index(brightness_percents, brightness_count, brightness);
                bruce_result_t brightness_result = dialog__choice_ex(
                    "Brightness", NULL, brightness_choices, brightness_count, &brightness_selected,
                    BRUCE_DIALOG_WINDOW
                );
                if (brightness_result == BRUCE_OK && brightness_selected < brightness_count)
                    result = config_app__set_brightness_percent(brightness_percents[brightness_selected]);
            } else if (strcmp(action, "dim") == 0) {
                bruce_dialog_choice_t dim_choices[5];
                for (size_t i = 0; i < 5; ++i)
                    dim_choices[i] = (bruce_dialog_choice_t){.label = dim_labels[i], .value = dim_labels[i]};
                size_t dim_selected = config_app__closest_index(dim_seconds, 5, dim_timeout);
                bruce_result_t dim_result =
                    dialog__choice_ex("Dim time", NULL, dim_choices, 5, &dim_selected, BRUCE_DIALOG_WINDOW);
                if (dim_result == BRUCE_OK && dim_selected < 5)
                    result = config__set_display_dim_timeout(dim_seconds[dim_selected]);
            } else if (strcmp(action, "sleep") == 0) {
                bruce_dialog_choice_t sleep_choices[6];
                for (size_t i = 0; i < 6; ++i)
                    sleep_choices[i] = (bruce_dialog_choice_t){.label = sleep_labels[i], .value = sleep_labels[i]};
                size_t sleep_selected = config_app__closest_index(sleep_seconds, 6, sleep_timeout);
                bruce_result_t sleep_result =
                    dialog__choice_ex("Sleep time", NULL, sleep_choices, 6, &sleep_selected, BRUCE_DIALOG_WINDOW);
                if (sleep_result == BRUCE_OK && sleep_selected < 6)
                    result = config__set_display_sleep_timeout(sleep_seconds[sleep_selected]);
            } else if (strcmp(action, "keyboard_light") == 0) {
                bruce_dialog_choice_t light_choices[5];
                for (size_t i = 0; i < 5; ++i)
                    light_choices[i] = (bruce_dialog_choice_t){.label = light_labels[i], .value = light_labels[i]};
                size_t light_selected = config_app__closest_index(light_percents, 5, light);
                bruce_result_t light_result =
                    dialog__choice_ex("Keyboard light", NULL, light_choices, 5, &light_selected, BRUCE_DIALOG_WINDOW);
                if (light_result == BRUCE_OK && light_selected < 5)
                    result = device__set_keyboard_light(light_percents[light_selected]);
            } else if (strcmp(action, "rotation") == 0) {
                bruce_dialog_choice_t rotation_choices[4];
                for (size_t i = 0; i < 4; ++i)
                    rotation_choices[i] =
                        (bruce_dialog_choice_t){.label = rotation_labels[i], .value = rotation_labels[i]};
                size_t rotation_selected = (size_t)rotation;
                bruce_result_t rotation_result =
                    dialog__choice_ex("Orientation", NULL, rotation_choices, 4, &rotation_selected, BRUCE_DIALOG_WINDOW);
                if (rotation_result == BRUCE_OK && rotation_selected < 4) {
                    bool live_applied = false;
                    result = config_app__set_rotation((int)rotation_selected, &live_applied);
                    reboot_notice = result == BRUCE_OK && !live_applied;
                }
            } else if (strcmp(action, "ui_scale") == 0) {
                static const char *const scale_labels[4] = {"1x", "2x", "3x", "4x"};
                bruce_dialog_choice_t scale_choices[4];
                for (size_t i = 0; i < 4; ++i)
                    scale_choices[i] = (bruce_dialog_choice_t){.label = scale_labels[i], .value = scale_labels[i]};
                size_t scale_selected = ui_scale >= 1 && ui_scale <= 4 ? (size_t)(ui_scale - 1) : 0;
                bruce_result_t scale_result =
                    dialog__choice_ex("Text size", NULL, scale_choices, 4, &scale_selected, BRUCE_DIALOG_WINDOW);
                if (scale_result == BRUCE_OK && scale_selected < 4)
                    result = config__set_display_ui_scale((int)scale_selected + 1);
            } else if (strcmp(action, "ui_color") == 0) {
                result = config_app__theme_gui();
            } else if (strcmp(action, "high_contrast") == 0) {
                result = config__set_display_high_contrast(!high_contrast);
            } else if (strcmp(action, "full_refresh") == 0) {
                result = config_app__full_refresh_gui();
            } else if (strcmp(action, "dither") == 0) {
                result = config_app__dither_gui();
            } else if (strcmp(action, "buffered") == 0) {
                result = config__set_display_buffered_rendering(!buffered);
                reboot_notice = true;
            }
        }
        memory__free(brightness_label);
        memory__free(dim_label);
        memory__free(rotation_label);
        memory__free(buffered_label);
        memory__free(light_label);
        memory__free(sleep_label);
        memory__free(choices);
        if (back) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (reboot_notice)
            (void)dialog__message(BRUCE_DIALOG_INFO, "Display & UI", "Setting saved; reboot to apply");
    }
}

static int config_app__display_cli(
    ArgParser *display_parser, ArgParser *buffered, ArgParser *brightness, ArgParser *dim, ArgParser *rotation,
    ArgParser *full_refresh, ArgParser *dither, ArgParser *keyboard_light, ArgParser *sleep, ArgParser *text_size
) {
    ArgParser *action = ap_get_cmd_parser(display_parser);
    int dither_mode = config__get_display_dither();
    const char *dither_name =
        dither_mode >= 0 && dither_mode < BRUCE_DISPLAY_DITHER_COUNT ? s_dither_names[dither_mode] : "?";
    if (action == NULL) {
        int dim_timeout = config__get_display_dim_timeout();
        stdio__printf(
            "Buffered rendering: %s (reboot required after changes)\n"
            "Brightness: %d%%\n"
            "Dim time: %ds (0 = off)\n"
            "Sleep time: %ds (0 = never)\n"
            "Orientation: %d deg\n"
            "Text size: %dx\n",
            config__get_display_buffered_rendering() ? "on" : "off",
            config__get_display_brightness(),
            dim_timeout,
            config__get_display_sleep_timeout(),
            config__get_display_rotation() * 90,
            config__get_display_ui_scale()
        );
        if (device__has_keyboard_light()) stdio__printf("Keyboard light: %d%%\n", config__get_keyboard_light());
        if (display__is_epaper()) {
            stdio__printf(
                "Full refresh every: %d updates (0 = never)\nDithering: %s\n",
                config__get_display_full_refresh_every(), dither_name
            );
        }
        return BRUCE_OK;
    }
    if (action == buffered) {
        const char *state = ap_get_arg(buffered, "state");
        if (state == NULL) {
            stdio__printf(
                "Buffered rendering: %s\n", config__get_display_buffered_rendering() ? "on" : "off"
            );
            return BRUCE_OK;
        }
        bool value;
        return config_app__parse_on_off(state, &value) ? config__set_display_buffered_rendering(value)
                                                       : BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (action == brightness) {
        const char *percent = ap_get_arg(brightness, "percent");
        if (percent == NULL) {
            stdio__printf("Brightness: %d%%\n", config__get_display_brightness());
            return BRUCE_OK;
        }
        char *end = NULL;
        long value = strtol(percent, &end, 10);
        if (end == percent || *end != '\0' || value < 0 || value > 100) return BRUCE_ERR_INVALID_ARGUMENT;
        return config_app__set_brightness_percent((int)value);
    }
    if (action == text_size) {
        const char *scale = ap_get_arg(text_size, "scale");
        if (scale == NULL) {
            stdio__printf("Text size: %dx\n", config__get_display_ui_scale());
            return BRUCE_OK;
        }
        char *end = NULL;
        long value = strtol(scale, &end, 10);
        if (end == scale || *end != '\0' || value < 1 || value > 4) return BRUCE_ERR_INVALID_ARGUMENT;
        return config__set_display_ui_scale((int)value);
    }
    if (action == sleep) {
        const char *seconds = ap_get_arg(sleep, "seconds");
        if (seconds == NULL) {
            stdio__printf("Sleep time: %ds (0 = never)\n", config__get_display_sleep_timeout());
            return BRUCE_OK;
        }
        char *end = NULL;
        long value = strtol(seconds, &end, 10);
        if (end == seconds || *end != '\0' || value < 0 || value > 3600) return BRUCE_ERR_INVALID_ARGUMENT;
        return config__set_display_sleep_timeout((int)value);
    }
    if (action == keyboard_light) {
        const char *percent = ap_get_arg(keyboard_light, "percent");
        if (percent == NULL) {
            stdio__printf("Keyboard light: %d%%\n", config__get_keyboard_light());
            return BRUCE_OK;
        }
        char *end = NULL;
        long value = strtol(percent, &end, 10);
        if (end == percent || *end != '\0' || value < 0 || value > 100) return BRUCE_ERR_INVALID_ARGUMENT;
        return device__set_keyboard_light((int)value);
    }
    if (action == dim) {
        const char *seconds = ap_get_arg(dim, "seconds");
        if (seconds == NULL) {
            stdio__printf("Dim time: %ds (0 = off)\n", config__get_display_dim_timeout());
            return BRUCE_OK;
        }
        char *end = NULL;
        long value = strtol(seconds, &end, 10);
        if (end == seconds || *end != '\0' || value < 0 || value > 60) return BRUCE_ERR_INVALID_ARGUMENT;
        return config__set_display_dim_timeout((int)value);
    }
    if (action == rotation) {
        const char *degrees = ap_get_arg(rotation, "degrees");
        if (degrees == NULL) {
            stdio__printf("Orientation: %d deg\n", config__get_display_rotation() * 90);
            return BRUCE_OK;
        }
        int turns;
        if (strcmp(degrees, "0") == 0) turns = 0;
        else if (strcmp(degrees, "90") == 0) turns = 1;
        else if (strcmp(degrees, "180") == 0) turns = 2;
        else if (strcmp(degrees, "270") == 0) turns = 3;
        else return BRUCE_ERR_INVALID_ARGUMENT;
        return config_app__set_rotation(turns, NULL);
    }
    if (action == full_refresh) {
        const char *updates = ap_get_arg(full_refresh, "updates");
        if (updates == NULL) {
            stdio__printf(
                "Full refresh every: %d updates (0 = never)\n", config__get_display_full_refresh_every()
            );
            return BRUCE_OK;
        }
        char *end = NULL;
        long value = strtol(updates, &end, 10);
        if (end == updates || *end != '\0' || value < 0 || value > 1000) return BRUCE_ERR_INVALID_ARGUMENT;
        return config__set_display_full_refresh_every((int)value);
    }
    if (action == dither) {
        const char *mode = ap_get_arg(dither, "mode");
        if (mode == NULL) {
            stdio__printf("Dithering: %s\n", dither_name);
            return BRUCE_OK;
        }
        if (strcmp(mode, "toggle") == 0) {
            int next = (dither_mode + 1) % BRUCE_DISPLAY_DITHER_COUNT;
            stdio__printf("Dithering: %s\n", s_dither_names[next]);
            return config__set_display_dither(next);
        }
        for (int i = 0; i < BRUCE_DISPLAY_DITHER_COUNT; ++i) {
            if (strcmp(mode, s_dither_names[i]) == 0) return config__set_display_dither(i);
        }
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    return BRUCE_ERR_INVALID_ARGUMENT;
}

typedef struct {
    bool input;
    bruce_audio_device_t devices[BRUCE_AUDIO_DEVICE_LIMIT];
    size_t count;
    uint32_t selected;
    bool host_active;
} config_audio_devices_t;

static void config_app__audio_devices(config_audio_devices_t *list, bool input) {
    list->input = input;
    list->count = input ? audio__inputs(list->devices, BRUCE_AUDIO_DEVICE_LIMIT)
                        : audio__outputs(list->devices, BRUCE_AUDIO_DEVICE_LIMIT);
    list->selected = input ? audio__selected_input() : audio__selected_output();
    list->host_active = usb__mode() == BRUCE_USB_MODE_HOST;
}

static bruce_result_t config_app__audio_devices_poll(void *context, bool *complete) {
    const config_audio_devices_t *previous = context;
    if (previous->host_active) (void)usb__host_devices_changed(NULL);
    config_audio_devices_t now;
    config_app__audio_devices(&now, previous->input);
    *complete = now.count != previous->count || now.selected != previous->selected ||
                now.host_active != previous->host_active;
    for (size_t i = 0; i < now.count && !*complete; ++i) *complete = now.devices[i].id != previous->devices[i].id;
    return BRUCE_OK;
}

static int config_app__audio_device_gui(bool input) {
    const char *title = input ? "Microphone" : "Audio output";
    for (;;) {
        config_audio_devices_t list;
        config_app__audio_devices(&list, input);
        bruce_dialog_choice_t choices[BRUCE_AUDIO_DEVICE_LIMIT + 2] = {0};
        for (size_t i = 0; i < list.count; ++i) {
            choices[i] = (bruce_dialog_choice_t){
                .label = list.devices[i].name,
                .icon_name = list.devices[i].usb ? "usb" : input ? "microphone" : "volume-high",
                .right_text = list.selected == list.devices[i].id ? "Active" : NULL,
            };
        }
        size_t back = list.count;
        if (!list.host_active && usb__mode_supported(BRUCE_USB_MODE_HOST))
            choices[back++].label = "Enable USB Host";
        choices[back].label = "Back";

        size_t selected = 0;
        bool changed = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = config_app__audio_devices_poll,
            .poll_context = &list,
            .poll_interval_ms = 250,
            .out_poll_complete = &changed,
        };
        const char *hint = list.count != 0    ? NULL
                           : list.host_active ? "Waiting for a USB device"
                           : input            ? "This board has no microphone"
                                              : "This board has no speaker";
        bruce_result_t result = dialog__choice_ex(title, hint, choices, back + 1, &selected, &options);
        if (result == BRUCE_ERR_CANCELLED) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (changed) continue;
        if (selected == back) return BRUCE_OK;
        if (selected >= list.count) result = usb__set_mode(BRUCE_USB_MODE_HOST);
        else if (input) result = audio__select_input(list.devices[selected].id);
        else result = audio__select_output(list.devices[selected].id);
        if (result != BRUCE_OK) {
            const char *message = selected < list.count && result == BRUCE_ERR_UNSUPPORTED
                                      ? "USB output requires UAC 1.0 and 48 kHz, 16-bit PCM."
                                      : result__to_string(result);
            (void)dialog__message(BRUCE_DIALOG_ERROR, title, message);
        }
    }
}

/* Lists the devices, or selects one by its place in that list. */
static int config_app__audio_device_cli(bool input, const char *number) {
    config_audio_devices_t list;
    config_app__audio_devices(&list, input);
    if (number == NULL) {
        for (size_t i = 0; i < list.count; ++i)
            stdio__printf("%c %u: %s\n", list.devices[i].id == list.selected ? '*' : ' ', (unsigned)i + 1u,
                          list.devices[i].name);
        if (list.count == 0) stdio__printf("None\n");
        return BRUCE_OK;
    }
    char *end = NULL;
    long value = strtol(number, &end, 10);
    if (end == number || *end != '\0' || value < 1 || (size_t)value > list.count) return BRUCE_ERR_INVALID_ARGUMENT;
    uint32_t id = list.devices[value - 1].id;
    return input ? audio__select_input(id) : audio__select_output(id);
}

static int config_app__audio_gui(void) {
    static const int volume_percents[6] = {100, 80, 60, 40, 20, 0};
    static const char *const volume_labels[6] = {"100%", "80%", "60%", "40%", "20%", "0%"};
    for (;;) {
        bool enabled = config__get_sound_enabled();
        int volume = config__get_sound_volume();
        char enabled_label[32], volume_label[32];
        snprintf(enabled_label, sizeof(enabled_label), "Sound: %s", enabled ? "ON" : "OFF");
        snprintf(volume_label, sizeof(volume_label), "Volume: %d%%", volume);
        const bruce_dialog_choice_t choices[] = {
            {.label = enabled_label, .value = "enabled"},
            {.label = volume_label,  .value = "volume" },
            {.label = "Output device", .value = "output"},
            {.label = "Microphone", .value = "microphone"},
            {.label = "Back",        .value = "back"   },
        };
        size_t selected = 0;
        bruce_result_t result = dialog__choice_ex("Audio", NULL, choices, 5, &selected, BRUCE_DIALOG_WINDOW);
        const char *action = result == BRUCE_OK && selected < 5 ? choices[selected].value : "back";
        bool back = result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && strcmp(action, "back") == 0);
        if (!back && result == BRUCE_OK) {
            if (strcmp(action, "enabled") == 0) {
                result = config__set_sound_enabled(!enabled);
            } else if (strcmp(action, "output") == 0) {
                result = config_app__audio_device_gui(false);
            } else if (strcmp(action, "microphone") == 0) {
                result = config_app__audio_device_gui(true);
            } else if (strcmp(action, "volume") == 0) {
                bruce_dialog_choice_t volume_choices[6];
                for (size_t i = 0; i < 6; ++i)
                    volume_choices[i] =
                        (bruce_dialog_choice_t){.label = volume_labels[i], .value = volume_labels[i]};
                size_t volume_selected = config_app__closest_index(volume_percents, 6, volume);
                bruce_result_t volume_result =
                    dialog__choice_ex("Volume", NULL, volume_choices, 6, &volume_selected, BRUCE_DIALOG_WINDOW);
                if (volume_result == BRUCE_OK && volume_selected < 6)
                    result = config__set_sound_volume(volume_percents[volume_selected]);
            }
        }
        if (back) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
    }
}

static int config_app__audio_cli(
    ArgParser *audio_parser, ArgParser *enabled, ArgParser *volume, ArgParser *output, ArgParser *microphone
) {
    ArgParser *action = ap_get_cmd_parser(audio_parser);
    if (action == NULL) {
        stdio__printf(
            "Sound: %s\nVolume: %d%%\n", config__get_sound_enabled() ? "on" : "off", config__get_sound_volume()
        );
        return BRUCE_OK;
    }
    if (action == enabled) {
        const char *state = ap_get_arg(enabled, "state");
        if (state == NULL) {
            stdio__printf("Sound: %s\n", config__get_sound_enabled() ? "on" : "off");
            return BRUCE_OK;
        }
        bool value;
        return config_app__parse_on_off(state, &value) ? config__set_sound_enabled(value)
                                                        : BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (action == volume) {
        const char *percent = ap_get_arg(volume, "percent");
        if (percent == NULL) {
            stdio__printf("Volume: %d%%\n", config__get_sound_volume());
            return BRUCE_OK;
        }
        char *end = NULL;
        long value = strtol(percent, &end, 10);
        if (end == percent || *end != '\0' || value < 0 || value > 100) return BRUCE_ERR_INVALID_ARGUMENT;
        return config__set_sound_volume((int)value);
    }
    if (action == output) return config_app__audio_device_cli(false, ap_get_arg(output, "number"));
    if (action == microphone) return config_app__audio_device_cli(true, ap_get_arg(microphone, "number"));
    return BRUCE_ERR_INVALID_ARGUMENT;
}

static const char *config_app__data_state(bruce_cellular_data_state_t state) {
    switch (state) {
        case BRUCE_CELLULAR_DATA_OFF: return "off";
        case BRUCE_CELLULAR_DATA_WAITING: return "waiting for the network";
        case BRUCE_CELLULAR_DATA_CONNECTING: return "connecting";
        case BRUCE_CELLULAR_DATA_CONNECTED: return "connected";
        case BRUCE_CELLULAR_DATA_FAILED: return "the modem could not start it";
    }
    return "";
}

static int config_app__mobile_gui(void) {
    if (!cellular__is_available()) {
        dialog__message(BRUCE_DIALOG_INFO, "Mobile data", "This device has no cellular modem");
        return BRUCE_OK;
    }
    for (;;) {
        bruce_cellular_data_status_t data;
        bruce_result_t result = cellular__get_data_status(&data);
        if (result != BRUCE_OK) return result;
        char data_label[32], apn_label[24 + BRUCE_CELLULAR_APN_MAX], message[64];
        snprintf(data_label, sizeof(data_label), "Mobile data: %s", data.enabled ? "ON" : "OFF");
        snprintf(apn_label, sizeof(apn_label), "APN: %s", data.apn[0] != '\0' ? data.apn : "automatic");
        snprintf(
            message, sizeof(message), "Status: %s%s%s", config_app__data_state(data.state),
            data.ip[0] != '\0' ? ", IP " : "", data.ip
        );
        const bruce_dialog_choice_t choices[] = {
            {.label = data_label, .value = "data"},
            {.label = apn_label,  .value = "apn" },
            {.label = "Back",     .value = "back"},
        };
        size_t selected = 0;
        result = dialog__choice_ex("Mobile data", message, choices, 3, &selected, BRUCE_DIALOG_WINDOW);
        if (result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && selected == 2)) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (selected == 0) {
            result = cellular__set_data(!data.enabled);
        } else {
            char apn[BRUCE_CELLULAR_APN_MAX];
            if (dialog__text_input("APN", "Empty: automatic", data.apn, false, apn, sizeof(apn)) != BRUCE_OK)
                continue;
            if (cellular__set_apn(apn) != BRUCE_OK)
                dialog__message(BRUCE_DIALOG_ERROR, "APN", "Use letters, digits, dots and dashes");
        }
        if (result != BRUCE_OK) return result;
    }
}

typedef struct {
    bruce_usb_mode_t mode;
    const char *name;  /* For "config usb mode <name>". */
    const char *label;
    const char *hint; /* Printed by "config usb mode <name>". */
} config_app__usb_mode_info_t;

static const config_app__usb_mode_info_t s_usb_modes[] = {
    {BRUCE_USB_MODE_CONSOLE, "console", "Serial", "USB serial console (default)."},
    {BRUCE_USB_MODE_HOST, "host", "Host",
     "Keyboard, mouse, USB drive (/usb), or serial adapter."},
    {BRUCE_USB_MODE_DRIVE, "drive", "USB Drive (SD Card)",
     "Shares the SD card with a computer. Eject it there before switching back."},
    {BRUCE_USB_MODE_MTP, "mtp", "MTP File Transfer",
     "Shares internal storage and SD. macOS needs an MTP app."},
    {BRUCE_USB_MODE_HID, "hid", "HID BadUSB",
     "Keyboard and mouse for BadUSB, Remote Keyboard, and Clicker."},
};
#define CONFIG_APP__USB_MODE_COUNT (sizeof(s_usb_modes) / sizeof(s_usb_modes[0]))

static const config_app__usb_mode_info_t *config_app__usb_mode_info(bruce_usb_mode_t mode) {
    for (size_t i = 0; i < CONFIG_APP__USB_MODE_COUNT; ++i) {
        if (s_usb_modes[i].mode == mode) return &s_usb_modes[i];
    }
    return &s_usb_modes[0];
}

static const char *config_app__usb_status(bruce_usb_mode_t mode) {
    if (mode == BRUCE_USB_MODE_CONSOLE) return "";
    if (mode == BRUCE_USB_MODE_HOST) return usb__connected() ? "device connected" : "waiting for a device";
    return usb__connected() ? "computer connected" : "waiting for a computer";
}

static const char *config_app__usb_error(bruce_usb_mode_t mode, bruce_result_t result) {
    if (result == BRUCE_ERR_BUSY && mode == BRUCE_USB_MODE_HOST) return "Unplug the computer or charger first";
    if (result == BRUCE_ERR_BUSY && mode == BRUCE_USB_MODE_DRIVE) return "Close the files open on the SD card first";
    if (result == BRUCE_ERR_NOT_FOUND && mode == BRUCE_USB_MODE_DRIVE) return "No SD card";
    if (result == BRUCE_ERR_NOT_INITIALIZED) return "Copy usb_storage_" CONFIG_IDF_TARGET ".so to /lib first";
    if (result == BRUCE_ERR_UNSUPPORTED) return "This device can't do that";
    return result__to_string(result);
}

/* Switches now and remembers it for the next boots (Host never is). */
static bruce_result_t config_app__usb_switch(bruce_usb_mode_t mode) {
    bruce_result_t result = usb__set_mode(mode);
    if (result != BRUCE_OK) return result;
    return usb__set_boot_mode(mode);
}

static int config_app__usb_mode_gui(void) {
    for (;;) {
        bruce_usb_mode_t current = usb__mode();
        char title[64];
        snprintf(title, sizeof(title), "USB Mode (selected: %s)", config_app__usb_mode_info(current)->label);
        bruce_dialog_choice_t choices[CONFIG_APP__USB_MODE_COUNT + 1];
        size_t count = 0;
        for (size_t i = 0; i < CONFIG_APP__USB_MODE_COUNT; ++i) {
            if (!usb__mode_supported(s_usb_modes[i].mode)) continue;
            /* Host takes Serial's place as the default: the console isn't on this port. */
            if (s_usb_modes[i].mode == BRUCE_USB_MODE_CONSOLE && usb__host_by_default()) continue;
            choices[count++] = (bruce_dialog_choice_t){
                .label = s_usb_modes[i].label,
                .value = s_usb_modes[i].name,
                .icon_name = s_usb_modes[i].mode == BRUCE_USB_MODE_DRIVE ? "sd" : NULL,
            };
        }
        choices[count++] = (bruce_dialog_choice_t){.label = "Back", .value = "back"};
        size_t selected = 0;
        bruce_result_t result = dialog__choice_ex(title, NULL, choices, count, &selected, BRUCE_DIALOG_WINDOW);
        if (result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && selected == count - 1)) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        bruce_usb_mode_t mode = BRUCE_USB_MODE_CONSOLE;
        for (size_t i = 0; i < CONFIG_APP__USB_MODE_COUNT; ++i) {
            if (strcmp(s_usb_modes[i].name, choices[selected].value) == 0) mode = s_usb_modes[i].mode;
        }
        result = config_app__usb_switch(mode);
        if (result != BRUCE_OK) dialog__message(BRUCE_DIALOG_ERROR, "USB Mode", config_app__usb_error(mode, result));
    }
}

static const char *config_app__usb_device_icon(const bruce_usb_host_device_t *device) {
    const char *kind = device->kind;
    if (device->released) return "eject";
    if (strcmp(kind, "Keyboard") == 0) return "keyboard";
    if (strcmp(kind, "Mouse") == 0) return "mouse";
    if (strcmp(kind, "Gamepad") == 0) return "controller";
    if (strcmp(kind, "USB hub") == 0) return "usb";
    if (strcmp(kind, "USB drive") == 0) return "sd";
    if (strcmp(kind, "Ethernet adapter") == 0) return "lan-connect";
    if (strcmp(kind, "Serial adapter") == 0) return "console";
    if (strcmp(kind, "Audio device") == 0) return "volume-high";
    return "usb";
}

static bruce_result_t config_app__usb_devices_poll(void *context, bool *complete) {
    *complete = usb__host_devices_changed(context);
    return BRUCE_OK;
}

/* All that is known of it, to paste into a report. */
static void config_app__usb_copy_device(const bruce_usb_host_device_t *device) {
    const size_t size = BRUCE_USB_HOST_DETAIL_MAX + 96;
    char *text = malloc(size);
    bruce_result_t result = BRUCE_ERR_NO_MEMORY;
    if (text != NULL) {
        snprintf(text, size, "%s\nID %04x:%04x\nAddress %u, %u channels%s%s\n", device->kind, (unsigned)device->vid,
                 (unsigned)device->pid, (unsigned)device->address, (unsigned)device->channels_used,
                 device->detail != NULL ? "\n" : "", device->detail != NULL ? device->detail : "");
        result = clipboard__set_text(text);
        free(text);
    }
    (void)dialog__message(result == BRUCE_OK ? BRUCE_DIALOG_INFO : BRUCE_DIALOG_ERROR, "Copy device info",
                          result == BRUCE_OK ? "Copied to the clipboard" : result__to_string(result));
}

static int config_app__usb_devices_gui(void) {
    bruce_result_t result = usb__set_mode(BRUCE_USB_MODE_HOST);
    if (result != BRUCE_OK) {
        return dialog__message(BRUCE_DIALOG_ERROR, "USB Host devices", config_app__usb_error(BRUCE_USB_MODE_HOST, result));
    }
    for (;;) {
        bruce_usb_host_devices_t list;
        result = usb__host_devices(&list);
        if (result == BRUCE_ERR_INVALID_STATE) return BRUCE_OK;
        if (result != BRUCE_OK) {
            return dialog__message(BRUCE_DIALOG_INFO, "USB Host devices", result__to_string(result));
        }
        char title[32];
        snprintf(title, sizeof(title), "USB Host devices (%u/%u)", (unsigned)list.channels_used, (unsigned)list.channels_total);
        char labels[BRUCE_USB_HOST_DEVICE_LIMIT][40];
        char usage[BRUCE_USB_HOST_DEVICE_LIMIT][16];
        bruce_dialog_choice_t choices[BRUCE_USB_HOST_DEVICE_LIMIT + 1] = {0};
        for (size_t i = 0; i < list.count; ++i) {
            const bruce_usb_host_device_t *device = &list.devices[i];
            snprintf(labels[i], sizeof(labels[i]), "%u  %s", (unsigned)device->address, device->kind);
            choices[i].label = labels[i];
            choices[i].icon_name = config_app__usb_device_icon(device);
            snprintf(usage[i], sizeof(usage[i]), "%u ch%s", (unsigned)device->channels_used,
                     device->released ? " Released" : "");
            choices[i].right_text = usage[i];
        }
        choices[list.count].label = "Back";
        size_t selected = 0;
        bool changed;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = config_app__usb_devices_poll,
            .poll_context = &list,
            .poll_interval_ms = 250,
            .out_poll_complete = &changed,
        };
        /* A device takes its first channel before it has told what it is. */
        const char *hint = list.count > 0          ? NULL
                           : list.channels_used > 0 ? "Device found, but not identified"
                                                    : "Waiting for a USB device";
        result = dialog__choice_ex(title, hint, choices, list.count + 1, &selected, &options);
        if (result == BRUCE_ERR_CANCELLED) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (changed) continue;
        if (selected == list.count) return BRUCE_OK;

        const bruce_usb_host_device_t *device = &list.devices[selected];
        char id[12];
        snprintf(id, sizeof(id), "%04x:%04x", (unsigned)device->vid, (unsigned)device->pid);
        const bruce_dialog_choice_t actions[] = {
            {.label = "Back"},
            {.label = "Device info", .icon_name = "file-document"},
            {.label = "Copy device info", .icon_name = "content-copy"},
            {.label = strcmp(device->kind, "USB drive") == 0 ? "Eject drive" : "Release device",
             .icon_name = "eject"},
        };
        selected = 0;
        /* Some have nothing to release. */
        result = dialog__choice_ex(device->kind, id, actions, device->release_id != 0 ? 4 : 3, &selected,
                                   BRUCE_DIALOG_WINDOW);
        if (result != BRUCE_OK || selected == 0) continue;
        if (selected == 1) {
            char details[128]; /* The start of a long detail; copying takes all of it. */
            snprintf(details, sizeof(details), "%s%s%.95s", id, device->detail != NULL ? "\n" : "",
                     device->detail != NULL ? device->detail : "");
            (void)dialog__message(BRUCE_DIALOG_INFO, device->kind, details);
            continue;
        }
        if (selected == 2) {
            config_app__usb_copy_device(device);
            continue;
        }
        result = usb__host_release(device->release_id);
        if (result != BRUCE_OK) (void)dialog__message(BRUCE_DIALOG_ERROR, device->kind, result__to_string(result));
    }
}

static int config_app__usb_gui(void) {
    static const bruce_dialog_choice_t choices[] = {
        {.label = "USB Mode"}, {.label = "USB Host devices"}, {.label = "Back"},
    };
    for (;;) {
        size_t selected = 0;
        bruce_result_t result = dialog__choice_ex("USB", NULL, choices, 3, &selected, BRUCE_DIALOG_WINDOW);
        if (result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && selected == 2)) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (selected == 0) (void)config_app__usb_mode_gui();
        else (void)config_app__usb_devices_gui();
    }
}

static void config_app__usb_print(void) {
    bruce_usb_mode_t current = usb__mode();
    const char *status = config_app__usb_status(current);
    stdio__printf("USB mode: %s%s%s (at boot: %s)\n", config_app__usb_mode_info(current)->name,
                  status[0] != '\0' ? ", " : "", status, config_app__usb_mode_info(usb__boot_mode())->name);
}

/* "config usb": the mode; "config usb mode <name>": switch and remember;
 * "config usb host [on|off]": Host now (kept for old launcher menus);
 * "config usb type <text>": type on the computer in HID mode. */
static int config_app__usb_cli(ArgParser *usb, ArgParser *usb_mode, ArgParser *usb_host, ArgParser *usb_type) {
    ArgParser *action = ap_get_cmd_parser(usb);
    bruce_usb_mode_t mode = BRUCE_USB_MODE_CONSOLE;
    if (action == usb_mode) {
        const char *name = ap_get_arg(usb_mode, "name");
        if (name == NULL) {
            config_app__usb_print();
            return BRUCE_OK;
        }
        bool found = false;
        for (size_t i = 0; i < CONFIG_APP__USB_MODE_COUNT; ++i) {
            if (strcmp(s_usb_modes[i].name, name) == 0) {
                mode = s_usb_modes[i].mode;
                found = true;
            }
        }
        if (!found) return BRUCE_ERR_INVALID_ARGUMENT;
    } else if (action == usb_host) {
        const char *state = ap_get_arg(usb_host, "state");
        if (state != NULL && strcmp(state, "off") != 0 && strcmp(state, "on") != 0) return BRUCE_ERR_INVALID_ARGUMENT;
        if (state != NULL && strcmp(state, "off") == 0) {
            return usb__mode() == BRUCE_USB_MODE_HOST ? usb__set_mode(BRUCE_USB_MODE_CONSOLE) : BRUCE_OK;
        }
        mode = BRUCE_USB_MODE_HOST;
    } else if (action == usb_type) {
        const char *text = ap_get_arg(usb_type, "text");
        if (text == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
        bruce_result_t result = usb__hid_type(text);
        if (result == BRUCE_ERR_INVALID_STATE) stdio__printf("USB: switch to HID first (config usb mode hid)\n");
        if (result == BRUCE_ERR_NOT_FOUND) stdio__printf("USB: no computer connected\n");
        return result;
    } else {
        config_app__usb_print();
        return BRUCE_OK;
    }
    bruce_result_t result = config_app__usb_switch(mode);
    if (result != BRUCE_OK) {
        stdio__printf("USB mode: %s\n", config_app__usb_error(mode, result));
        return result;
    }
    stdio__printf("USB mode: %s. %s\n", config_app__usb_mode_info(mode)->name, config_app__usb_mode_info(mode)->hint);
    return BRUCE_OK;
}

/* ---- LEDs ("config led") -------------------------------------------------- */

#define CONFIG_APP__LED_SPEED_ENCODER 11  /* Steps the effect by the encoder (core/led). */
#define CONFIG_APP__LED_SPEED_ROTATION 12 /* Turns the effect with the knob: needs its detents in a turn. */

typedef struct {
    const char *name;
    uint32_t color;
} config_app__led_color_t;

/* Legacy Bruce's LED colour presets. */
static const config_app__led_color_t s_led_colors[] = {
    {"Off",        0x000000},
    {"Default",    0x960064},
    {"White",      0xFFFFFF},
    {"Red",        0xFF0000},
    {"Orange",     0xFF4500},
    {"Yellow",     0xFFFF00},
    {"Lime green", 0x7CFC00},
    {"Green",      0x008000},
    {"Cyan",       0x00FFFF},
    {"Blue",       0x0000FF},
    {"Magenta",    0xFF00FF},
    {"Pink",       0xFF1493},
};
#define CONFIG_APP__LED_COLOR_COUNT (sizeof(s_led_colors) / sizeof(s_led_colors[0]))

/* By the saved effect number; past the first three they need more than one LED. */
static const char *const s_led_effects[] = {
    "Solid color", "Breathe", "Color cycle", "Color wheel", "Chase",
    "Chase tail", "Rainbow chase", "Rainbow breathe", "Disco", "Fire",
};
#define CONFIG_APP__LED_EFFECT_COUNT (sizeof(s_led_effects) / sizeof(s_led_effects[0]))
#define CONFIG_APP__LED_SINGLE_EFFECTS 3

static size_t config_app__led_effects(void) {
    return device__led_count() > 1 ? CONFIG_APP__LED_EFFECT_COUNT : CONFIG_APP__LED_SINGLE_EFFECTS;
}

/* Effects that move along the ring, which the direction turns around. */
static bool config_app__led_effect_has_direction(int effect) {
    return effect == 2 || effect == 3 || effect == 4 || effect == 5 || effect == 6 || effect == 7;
}

static void config_app__led_color_name(uint32_t color, char *out, size_t size) {
    for (size_t i = 0; i < CONFIG_APP__LED_COLOR_COUNT; ++i) {
        if (s_led_colors[i].color == color) {
            snprintf(out, size, "%s", s_led_colors[i].name);
            return;
        }
    }
    snprintf(out, size, "#%06lX", (unsigned long)(color & 0xFFFFFF));
}

static void config_app__led_speed_name(int speed, char *out, size_t size) {
    if (speed == CONFIG_APP__LED_SPEED_ENCODER) snprintf(out, size, "Encoder");
    else if (speed == CONFIG_APP__LED_SPEED_ROTATION) snprintf(out, size, "Encoder rotation");
    else snprintf(out, size, "%d", speed);
}

/* One of red (shift 16), green (8) or blue (0), in steps of 5 as legacy does. */
static bruce_result_t config_app__led_channel_gui(const char *title, int shift) {
    enum { STEPS = 255 / 5 + 1 };
    uint32_t color = config__get_led_color();
    int current = (int)((color >> shift) & 0xFF);
    char labels[STEPS][4];
    bruce_dialog_choice_t choices[STEPS];
    size_t selected = 0;
    for (size_t i = 0; i < STEPS; ++i) {
        int value = (int)i * 5;
        snprintf(labels[i], sizeof(labels[i]), "%d", value);
        choices[i] = (bruce_dialog_choice_t){.label = labels[i], .value = labels[i]};
        if (current >= value) selected = i;
    }
    if (dialog__choice_ex(title, NULL, choices, STEPS, &selected, BRUCE_DIALOG_WINDOW) != BRUCE_OK ||
        selected >= STEPS)
        return BRUCE_OK;
    uint32_t value = (uint32_t)selected * 5;
    return config__set_led_color((color & ~(0xFFu << shift)) | (value << shift));
}

static bruce_result_t config_app__led_custom_gui(void) {
    for (;;) {
        const bruce_dialog_choice_t choices[] = {
            {.label = "Red",   .value = "r"   },
            {.label = "Green", .value = "g"   },
            {.label = "Blue",  .value = "b"   },
            {.label = "Back",  .value = "back"},
        };
        size_t selected = 0;
        if (dialog__choice_ex("Custom color", NULL, choices, 4, &selected, BRUCE_DIALOG_WINDOW) != BRUCE_OK ||
            selected >= 3)
            return BRUCE_OK;
        static const int shifts[] = {16, 8, 0};
        bruce_result_t result = config_app__led_channel_gui(choices[selected].label, shifts[selected]);
        if (result != BRUCE_OK) return result;
    }
}

static bruce_result_t config_app__led_color_gui(void) {
    bruce_dialog_choice_t choices[CONFIG_APP__LED_COLOR_COUNT + 1];
    uint32_t color = config__get_led_color();
    size_t selected = CONFIG_APP__LED_COLOR_COUNT;
    for (size_t i = 0; i < CONFIG_APP__LED_COLOR_COUNT; ++i) {
        choices[i] = (bruce_dialog_choice_t){.label = s_led_colors[i].name, .value = s_led_colors[i].name};
        if (s_led_colors[i].color == color) selected = i;
    }
    choices[CONFIG_APP__LED_COLOR_COUNT] = (bruce_dialog_choice_t){.label = "Custom color", .value = "custom"};
    size_t count = CONFIG_APP__LED_COLOR_COUNT + 1;
    if (dialog__choice_ex("Color", NULL, choices, count, &selected, BRUCE_DIALOG_WINDOW) != BRUCE_OK ||
        selected >= count)
        return BRUCE_OK;
    if (selected == CONFIG_APP__LED_COLOR_COUNT) return config_app__led_custom_gui();
    return config__set_led_color(s_led_colors[selected].color);
}

static bruce_result_t config_app__led_effect_gui(void) {
    bruce_dialog_choice_t choices[CONFIG_APP__LED_EFFECT_COUNT];
    size_t count = config_app__led_effects();
    for (size_t i = 0; i < count; ++i) {
        choices[i] = (bruce_dialog_choice_t){.label = s_led_effects[i], .value = s_led_effects[i]};
    }
    int effect = config__get_led_effect();
    size_t selected = effect >= 0 && (size_t)effect < count ? (size_t)effect : 0;
    if (dialog__choice_ex("Effect", NULL, choices, count, &selected, BRUCE_DIALOG_WINDOW) != BRUCE_OK ||
        selected >= count)
        return BRUCE_OK;
    return config__set_led_effect((int)selected);
}

static bruce_result_t config_app__led_speed_gui(void) {
    char labels[12][28];
    bruce_dialog_choice_t choices[12];
    size_t count = !input__has_encoder() ? 10 : input__encoder_detents_per_turn() > 0 ? 12 : 11;
    for (size_t i = 0; i < count; ++i) {
        if (i < 10) snprintf(labels[i], sizeof(labels[i]), "%d", (int)i + 1);
        else if (i == 10) snprintf(labels[i], sizeof(labels[i]), "Sync to encoder");
        else snprintf(labels[i], sizeof(labels[i]), "Sync to encoder rotation");
        choices[i] = (bruce_dialog_choice_t){.label = labels[i], .value = labels[i]};
    }
    int speed = config__get_led_effect_speed();
    size_t selected = speed >= 1 && (size_t)speed <= count ? (size_t)speed - 1 : 4;
    if (dialog__choice_ex("Speed", NULL, choices, count, &selected, BRUCE_DIALOG_WINDOW) != BRUCE_OK ||
        selected >= count)
        return BRUCE_OK;
    return config__set_led_effect_speed((int)selected + 1);
}

static bruce_result_t config_app__led_brightness_gui(void) {
    enum { LEVELS = 8 };
    static const int percents[LEVELS] = {0, 1, 5, 10, 25, 50, 75, 100};
    static const char *const labels[LEVELS] = {"Off", "1%", "5%", "10%", "25%", "50%", "75%", "100%"};
    bruce_dialog_choice_t choices[LEVELS];
    for (size_t i = 0; i < LEVELS; ++i) choices[i] = (bruce_dialog_choice_t){.label = labels[i], .value = labels[i]};
    size_t selected = config_app__closest_index(percents, LEVELS, config__get_led_brightness());
    if (dialog__choice_ex("Brightness", NULL, choices, LEVELS, &selected, BRUCE_DIALOG_WINDOW) != BRUCE_OK ||
        selected >= LEVELS)
        return BRUCE_OK;
    return config__set_led_brightness(percents[selected]);
}

static int config_app__led_gui(void) {
    if (device__led_count() == 0) {
        (void)dialog__message(BRUCE_DIALOG_INFO, "LED Config", "This device has no RGB LEDs.");
        return BRUCE_OK;
    }
    enum { ENABLED, COLOR, EFFECT, SPEED, DIRECTION, BRIGHTNESS, BACK, ENTRIES };
    size_t selected = 0;
    for (;;) {
        int effect = config__get_led_effect();
        int speed = config__get_led_effect_speed();
        int direction = config__get_led_effect_direction();
        char enabled_label[24], color_label[32], color_name[16], effect_label[32], speed_label[32],
            speed_name[20], direction_label[32], brightness_label[24];
        snprintf(enabled_label, sizeof(enabled_label), "LEDs: %s", config__get_led_enabled() ? "On" : "Off");
        config_app__led_color_name(config__get_led_color(), color_name, sizeof(color_name));
        snprintf(color_label, sizeof(color_label), "Color: %s", color_name);
        snprintf(effect_label, sizeof(effect_label), "Effect: %s",
                 effect >= 0 && (size_t)effect < CONFIG_APP__LED_EFFECT_COUNT ? s_led_effects[effect] : "?");
        config_app__led_speed_name(speed, speed_name, sizeof(speed_name));
        snprintf(speed_label, sizeof(speed_label), "Speed: %s", speed_name);
        snprintf(direction_label, sizeof(direction_label), "Direction: %s",
                 direction < 0 ? "Anti-clockwise" : "Clockwise");
        snprintf(brightness_label, sizeof(brightness_label), "Brightness: %d%%", config__get_led_brightness());
        const bruce_dialog_choice_t all[ENTRIES] = {
            [ENABLED] = {.label = enabled_label, .value = "enabled"},
            [COLOR] = {.label = color_label, .value = "color"},
            [EFFECT] = {.label = effect_label, .value = "effect"},
            [SPEED] = {.label = speed_label, .value = "speed"},
            [DIRECTION] = {.label = direction_label, .value = "direction"},
            [BRIGHTNESS] = {.label = brightness_label, .value = "brightness"},
            [BACK] = {.label = "Back", .value = "back"},
        };
        /* Speed for anything that moves, direction for what moves around the ring. */
        const bool shown[ENTRIES] = {
            [ENABLED] = true, [COLOR] = true, [EFFECT] = true, [SPEED] = effect != 0,
            [DIRECTION] = config_app__led_effect_has_direction(effect), [BRIGHTNESS] = true, [BACK] = true,
        };
        bruce_dialog_choice_t choices[ENTRIES];
        int ids[ENTRIES];
        size_t count = 0, at = 0;
        for (int i = 0; i < ENTRIES; ++i) {
            if (!shown[i]) continue;
            if ((size_t)i <= selected) at = count;
            choices[count] = all[i];
            ids[count++] = i;
        }
        bruce_result_t result = dialog__choice_ex("LED Config", NULL, choices, count, &at, BRUCE_DIALOG_WINDOW);
        if (result != BRUCE_OK || at >= count || ids[at] == BACK) return BRUCE_OK;
        selected = (size_t)ids[at];
        switch (ids[at]) {
        case ENABLED: result = config__set_led_enabled(!config__get_led_enabled()); break;
        case COLOR: result = config_app__led_color_gui(); break;
        case EFFECT: result = config_app__led_effect_gui(); break;
        case SPEED: result = config_app__led_speed_gui(); break;
        case DIRECTION: result = config__set_led_effect_direction(direction < 0 ? 1 : -1); break;
        case BRIGHTNESS: result = config_app__led_brightness_gui(); break;
        default: break;
        }
        if (result != BRUCE_OK) return result;
    }
}

/* "config led", "config led <setting> <value>": enabled on|off, color RRGGBB
 * or a preset name, effect <number or name>, speed 1-10|encoder|rotation, direction
 * cw|ccw, brightness 0-100. */
static int config_app__led_cli(ArgParser *led) {
    if (device__led_count() == 0) {
        stdio__printf("This device has no RGB LEDs\n");
        return BRUCE_ERR_UNSUPPORTED;
    }
    const char *setting = ap_get_arg(led, "setting");
    const char *value = ap_get_arg(led, "value");
    if (setting == NULL) {
        char color[16], speed[20];
        int effect = config__get_led_effect();
        config_app__led_color_name(config__get_led_color(), color, sizeof(color));
        config_app__led_speed_name(config__get_led_effect_speed(), speed, sizeof(speed));
        stdio__printf(
            "LEDs: %s (%u)\nColor: %s\nEffect: %s\nSpeed: %s\nDirection: %s\nBrightness: %d%%\n",
            config__get_led_enabled() ? "on" : "off", (unsigned)device__led_count(), color,
            effect >= 0 && (size_t)effect < CONFIG_APP__LED_EFFECT_COUNT ? s_led_effects[effect] : "?", speed,
            config__get_led_effect_direction() < 0 ? "anti-clockwise" : "clockwise", config__get_led_brightness()
        );
        return BRUCE_OK;
    }
    if (value == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    char *end = NULL;
    if (strcmp(setting, "enabled") == 0) {
        bool on;
        return config_app__parse_on_off(value, &on) ? config__set_led_enabled(on) : BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (strcmp(setting, "color") == 0) {
        for (size_t i = 0; i < CONFIG_APP__LED_COLOR_COUNT; ++i) {
            if (strcasecmp(value, s_led_colors[i].name) == 0) return config__set_led_color(s_led_colors[i].color);
        }
        if (*value == '#') ++value;
        unsigned long color = strtoul(value, &end, 16);
        if (end == value || *end != '\0' || strlen(value) != 6) return BRUCE_ERR_INVALID_ARGUMENT;
        return config__set_led_color((uint32_t)color);
    }
    if (strcmp(setting, "effect") == 0) {
        size_t count = config_app__led_effects();
        for (size_t i = 0; i < count; ++i) {
            if (strcasecmp(value, s_led_effects[i]) == 0) return config__set_led_effect((int)i);
        }
        long effect = strtol(value, &end, 10);
        if (end == value || *end != '\0' || effect < 0 || (size_t)effect >= count) return BRUCE_ERR_INVALID_ARGUMENT;
        return config__set_led_effect((int)effect);
    }
    if (strcmp(setting, "speed") == 0) {
        if (strcmp(value, "encoder") == 0) {
            return input__has_encoder() ? config__set_led_effect_speed(CONFIG_APP__LED_SPEED_ENCODER)
                                                 : BRUCE_ERR_UNSUPPORTED;
        }
        if (strcmp(value, "rotation") == 0) {
            return input__encoder_detents_per_turn() > 0 ? config__set_led_effect_speed(CONFIG_APP__LED_SPEED_ROTATION)
                                                         : BRUCE_ERR_UNSUPPORTED;
        }
        long speed = strtol(value, &end, 10);
        if (end == value || *end != '\0' || speed < 1 || speed > 10) return BRUCE_ERR_INVALID_ARGUMENT;
        return config__set_led_effect_speed((int)speed);
    }
    if (strcmp(setting, "direction") == 0) {
        if (strcmp(value, "cw") == 0 || strcmp(value, "clockwise") == 0) return config__set_led_effect_direction(1);
        if (strcmp(value, "ccw") == 0 || strcmp(value, "anti-clockwise") == 0)
            return config__set_led_effect_direction(-1);
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (strcmp(setting, "brightness") == 0) {
        long percent = strtol(value, &end, 10);
        if (end == value || *end != '\0' || percent < 0 || percent > 100) return BRUCE_ERR_INVALID_ARGUMENT;
        return config__set_led_brightness((int)percent);
    }
    return BRUCE_ERR_INVALID_ARGUMENT;
}

/* "config mobile", "config mobile data on|off", "config mobile apn <name>". */
static int config_app__mobile_cli(ArgParser *mobile) {
    if (!cellular__is_available()) {
        stdio__printf("This device has no cellular modem\n");
        return BRUCE_ERR_UNSUPPORTED;
    }
    const char *setting = ap_get_arg(mobile, "setting");
    const char *value = ap_get_arg(mobile, "value");
    if (setting != NULL && strcmp(setting, "data") == 0 && value != NULL) {
        bool on;
        return config_app__parse_on_off(value, &on) ? cellular__set_data(on) : BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (setting != NULL && strcmp(setting, "apn") == 0) return cellular__set_apn(value != NULL ? value : "");
    if (setting != NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_cellular_data_status_t data;
    bruce_result_t result = cellular__get_data_status(&data);
    if (result != BRUCE_OK) return result;
    stdio__printf(
        "Mobile data: %s (%s)\nAPN: %s\n", data.enabled ? "on" : "off", config_app__data_state(data.state),
        data.apn[0] != '\0' ? data.apn : "automatic"
    );
    if (data.ip[0] != '\0') stdio__printf("Address: %s\n", data.ip);
    return BRUCE_OK;
}

/* Reorders the startup apps, starting with `index` picked up, and persists
 * the new order in one write; `out_list_selected` follows that app. */
static bruce_result_t config_app__startup_reorder_gui(size_t index, size_t *out_list_selected) {
    const bruce_config_startup_apps_t *apps = config__get_startup_apps();
    if (apps == NULL || apps->count == 0) return BRUCE_OK;
    bruce_dialog_choice_t choices[BRUCE_CONFIG_STARTUP_APP_MAX_COUNT];
    size_t order[BRUCE_CONFIG_STARTUP_APP_MAX_COUNT];
    for (size_t i = 0; i < apps->count; ++i) {
        choices[i] = (bruce_dialog_choice_t){.label = apps->items[i], .value = apps->items[i]};
        order[i] = i;
    }
    bruce_result_t result = dialog__reorder("Reorder - Save is at the top", choices, apps->count, order, index, BRUCE_DIALOG_WINDOW);
    if (result == BRUCE_ERR_CANCELLED) return BRUCE_OK;
    if (result != BRUCE_OK) return result;
    const char *names[BRUCE_CONFIG_STARTUP_APP_MAX_COUNT];
    for (size_t i = 0; i < apps->count; ++i) {
        names[i] = apps->items[order[i]];
        if (order[i] == index) *out_list_selected = i;
    }
    return config__set_startup_apps(names, apps->count);
}

/* Per-item action sheet for one startup app: reorder the list, remove it, or
 * back out unchanged. A reorder updates `out_list_selected` to keep that
 * entry selected in the list. */
static bruce_result_t
config_app__startup_item_gui(const char *name, size_t index, size_t count, size_t *out_list_selected) {
    bruce_dialog_choice_t choices[3];
    size_t n = 0;
    bool has_reorder = count > 1;
    size_t reorder_index = n;
    if (has_reorder) choices[n++] = (bruce_dialog_choice_t){.label = "Reorder", .value = "reorder"};
    size_t remove_index = n;
    choices[n++] = (bruce_dialog_choice_t){.label = "Remove", .value = "remove"};
    size_t back_index = n;
    choices[n++] = (bruce_dialog_choice_t){.label = "Back", .value = "back"};

    size_t selected = 0;
    bruce_result_t result = dialog__choice_ex(name, NULL, choices, n, &selected, BRUCE_DIALOG_WINDOW);
    if (result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && selected == back_index)) return BRUCE_OK;
    if (result != BRUCE_OK) return result;
    if (has_reorder && selected == reorder_index) return config_app__startup_reorder_gui(index, out_list_selected);
    if (selected == remove_index) return config__remove_startup_app(name);
    return BRUCE_OK;
}

static int config_app__startup_gui(void) {
    size_t selected = 0;
    for (;;) {
        const bruce_config_startup_apps_t *apps = config__get_startup_apps();
        size_t count = apps != NULL ? apps->count : 0;
        bool can_add = count < BRUCE_CONFIG_STARTUP_APP_MAX_COUNT;
        size_t capacity = count + (can_add ? 2 : 1);
        bruce_dialog_choice_t *choices = memory__calloc(capacity, sizeof(*choices));
        if (choices == NULL) return BRUCE_ERR_NO_MEMORY;
        for (size_t i = 0; i < count; ++i)
            choices[i] = (bruce_dialog_choice_t){.label = apps->items[i], .value = apps->items[i]};
        size_t add_index = count;
        if (can_add) choices[add_index] = (bruce_dialog_choice_t){.label = "Add application", .value = "add"};
        size_t back_index = count + (can_add ? 1 : 0);
        choices[back_index] = (bruce_dialog_choice_t){.label = "Back", .value = "back"};

        if (selected > back_index) selected = back_index;
        bruce_result_t result =
            dialog__choice_ex("Startup apps", NULL, choices, back_index + 1, &selected, BRUCE_DIALOG_WINDOW);
        bool back = result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && selected == back_index);
        bruce_result_t action_result = BRUCE_OK;
        if (!back && result == BRUCE_OK) {
            if (can_add && selected == add_index) {
                char entered[BRUCE_CONFIG_STARTUP_APP_MAX_LEN + 1] = {0};
                if (dialog__text_input(
                        "Startup apps", "Command to launch", "", false, entered, sizeof(entered)
                    ) == BRUCE_OK &&
                    entered[0] != '\0') {
                    action_result = config__add_startup_app(entered);
                }
            } else if (selected < count) {
                action_result = config_app__startup_item_gui(apps->items[selected], selected, count, &selected);
            }
        }
        memory__free(choices);
        if (back) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (action_result != BRUCE_OK) return action_result;
    }
}

/* Named theme selection. Core (core_sdk/config.h) only stores and validates
 * the ten color_* roles; the catalog of names in theme_presets.h and the
 * UI/CLI to pick one are this module's job. */

static bruce_result_t config_app__theme_apply_preset(const config_app__theme_preset_t *preset) {
    bruce_config_theme_colors_t colors = {
        .primary = preset->primary,
        .secondary = preset->secondary,
        .background = preset->background,
        .surface = preset->surface,
        .text = preset->text,
        .text_muted = preset->text_muted,
        .border = preset->border,
        .success = preset->success,
        .warning = preset->warning,
        .error = preset->error,
    };
    return config__set_colors(&colors);
}

/* Case-insensitive, and treats '-'/'_' as interchangeable with a space, so
 * "Dark Gray", "dark-gray", and "dark_gray" all match the same preset --
 * that lets the CLI form skip shell-quoting a multi-word name. */
static bool config_app__theme_name_matches(const char *a, const char *b) {
    for (;;) {
        char ca = *a, cb = *b;
        if (ca == '-' || ca == '_') ca = ' ';
        if (cb == '-' || cb == '_') cb = ' ';
        if (tolower((unsigned char)ca) != tolower((unsigned char)cb)) return false;
        if (ca == '\0') return true;
        a++;
        b++;
    }
}

static const config_app__theme_preset_t *config_app__find_theme_preset(const char *name) {
    if (name == NULL) return NULL;
    for (size_t i = 0; i < CONFIG_APP__THEME_PRESET_COUNT; ++i) {
        if (config_app__theme_name_matches(name, CONFIG_APP__THEME_PRESETS[i].name)) {
            return &CONFIG_APP__THEME_PRESETS[i];
        }
    }
    return NULL;
}

static int config_app__theme_list_cli(void) {
    for (size_t i = 0; i < CONFIG_APP__THEME_PRESET_COUNT; ++i) {
        stdio__printf("%s\n", CONFIG_APP__THEME_PRESETS[i].name);
    }
    return BRUCE_OK;
}

static int config_app__theme_show_colors(void) {
    stdio__printf(
        "primary=%04x secondary=%04x background=%04x\n",
        config__get_color_primary(),
        config__get_color_secondary(),
        config__get_color_background()
    );
    stdio__printf(
        "surface=%04x text=%04x textMuted=%04x border=%04x\n",
        config__get_color_surface(),
        config__get_color_text(),
        config__get_color_text_muted(),
        config__get_color_border()
    );
    stdio__printf(
        "success=%04x warning=%04x error=%04x\n",
        config__get_color_success(),
        config__get_color_warning(),
        config__get_color_error()
    );
    return BRUCE_OK;
}

static int config_app__theme_set_cli(const char *name) {
    const config_app__theme_preset_t *preset = config_app__find_theme_preset(name);
    if (preset == NULL) {
        stdio__printf("theme: unknown preset '%s' (see 'config theme list')\n", name != NULL ? name : "");
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    bruce_result_t result = config_app__theme_apply_preset(preset);
    if (result != BRUCE_OK) stdio__printf("theme: failed to apply '%s' (%d)\n", preset->name, result);
    return result;
}

/* `role` is one of the ten color_* names in core_sdk/config.h (textMuted may
 * also be written text-muted/text_muted); `hex` is anything
 * config__parse_theme_color() accepts. */
static bruce_result_t config_app__theme_set_color(const char *role, const char *hex) {
    uint16_t value;
    if (role == NULL || !config__parse_theme_color(hex, &value)) return BRUCE_ERR_INVALID_ARGUMENT;
    if (strcasecmp(role, "primary") == 0) return config__set_color_primary(value);
    if (strcasecmp(role, "secondary") == 0) return config__set_color_secondary(value);
    if (strcasecmp(role, "background") == 0) return config__set_color_background(value);
    if (strcasecmp(role, "surface") == 0) return config__set_color_surface(value);
    if (strcasecmp(role, "text") == 0) return config__set_color_text(value);
    if (strcasecmp(role, "textmuted") == 0 || strcasecmp(role, "text-muted") == 0 ||
        strcasecmp(role, "text_muted") == 0)
        return config__set_color_text_muted(value);
    if (strcasecmp(role, "border") == 0) return config__set_color_border(value);
    if (strcasecmp(role, "success") == 0) return config__set_color_success(value);
    if (strcasecmp(role, "warning") == 0) return config__set_color_warning(value);
    if (strcasecmp(role, "error") == 0) return config__set_color_error(value);
    return BRUCE_ERR_INVALID_ARGUMENT;
}

static int config_app__theme_set_color_cli(const char *role, const char *hex) {
    bruce_result_t result = config_app__theme_set_color(role, hex);
    if (result != BRUCE_OK) stdio__printf("theme: unknown role or invalid color\n");
    return result;
}

static int config_app__theme_gui(void) {
    size_t selected = 0;
    for (;;) {
        size_t capacity = CONFIG_APP__THEME_PRESET_COUNT + 1;
        bruce_dialog_choice_t *choices = memory__calloc(capacity, sizeof(*choices));
        if (choices == NULL) return BRUCE_ERR_NO_MEMORY;
        size_t count = 0;
        for (; count < CONFIG_APP__THEME_PRESET_COUNT; ++count) {
            choices[count] = (bruce_dialog_choice_t){.label = CONFIG_APP__THEME_PRESETS[count].name,
                                                     .value = CONFIG_APP__THEME_PRESETS[count].name};
        }
        choices[count] = (bruce_dialog_choice_t){.label = "Back", .value = "back"};
        count++;
        bruce_result_t result = dialog__choice_ex("Theme", NULL, choices, count, &selected, BRUCE_DIALOG_WINDOW);
        bool back = result == BRUCE_ERR_CANCELLED ||
                    (result == BRUCE_OK && strcmp(choices[selected].value, "back") == 0);
        if (!back && result == BRUCE_OK) {
            const config_app__theme_preset_t *preset = config_app__find_theme_preset(choices[selected].value);
            if (preset != NULL) result = config_app__theme_apply_preset(preset);
        }
        memory__free(choices);
        if (back) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
    }
}

int config_app_main(int argc, char **argv) {
    ArgParser *root = ap_new_parser();
    if (root == NULL) return BRUCE_ERR_NO_MEMORY;
    ap_set_helptext(root, "Configure BruceOS settings.");

    ArgParser *system = ap_new_cmd(root, "system");
    ArgParser *clock = system != NULL ? ap_new_cmd(system, "clock") : NULL;
    ArgParser *show = clock != NULL ? ap_new_cmd(clock, "show") : NULL;
    ArgParser *sync = clock != NULL ? ap_new_cmd(clock, "sync") : NULL;
    ArgParser *ntp = clock != NULL ? ap_new_cmd(clock, "ntp") : NULL;
    ArgParser *timezone = clock != NULL ? ap_new_cmd(clock, "timezone") : NULL;
    ArgParser *dst = clock != NULL ? ap_new_cmd(clock, "dst") : NULL;
    ArgParser *format = clock != NULL ? ap_new_cmd(clock, "format") : NULL;
    ArgParser *set = clock != NULL ? ap_new_cmd(clock, "set") : NULL;
    ArgParser *startup = system != NULL ? ap_new_cmd(system, "startup") : NULL;
    ArgParser *startup_add = startup != NULL ? ap_new_cmd(startup, "add") : NULL;
    ArgParser *startup_remove = startup != NULL ? ap_new_cmd(startup, "remove") : NULL;
    ArgParser *startup_up = startup != NULL ? ap_new_cmd(startup, "up") : NULL;
    ArgParser *startup_down = startup != NULL ? ap_new_cmd(startup, "down") : NULL;
    ArgParser *instant_boot = system != NULL ? ap_new_cmd(system, "instant-boot") : NULL;
    ArgParser *instant_boot_toggle = instant_boot != NULL ? ap_new_cmd(instant_boot, "toggle") : NULL;
    ArgParser *wifi_startup = system != NULL ? ap_new_cmd(system, "wifi-startup") : NULL;
    ArgParser *wifi_startup_toggle = wifi_startup != NULL ? ap_new_cmd(wifi_startup, "toggle") : NULL;
    ArgParser *display = ap_new_cmd(root, "display");
    ArgParser *display_buffered = display != NULL ? ap_new_cmd(display, "buffered") : NULL;
    ArgParser *display_brightness = display != NULL ? ap_new_cmd(display, "brightness") : NULL;
    ArgParser *display_dim = display != NULL ? ap_new_cmd(display, "dim") : NULL;
    ArgParser *display_rotation = display != NULL ? ap_new_cmd(display, "rotation") : NULL;
    ArgParser *display_full_refresh = display != NULL ? ap_new_cmd(display, "full-refresh") : NULL;
    ArgParser *display_dither = display != NULL ? ap_new_cmd(display, "dither") : NULL;
    ArgParser *display_keyboard_light = display != NULL ? ap_new_cmd(display, "keyboard-light") : NULL;
    ArgParser *display_sleep = display != NULL ? ap_new_cmd(display, "sleep") : NULL;
    ArgParser *display_text_size = display != NULL ? ap_new_cmd(display, "text-size") : NULL;
    ArgParser *theme = ap_new_cmd(root, "theme");
    ArgParser *theme_list = theme != NULL ? ap_new_cmd(theme, "list") : NULL;
    ArgParser *theme_set = theme != NULL ? ap_new_cmd(theme, "set") : NULL;
    ArgParser *theme_get = theme != NULL ? ap_new_cmd(theme, "get") : NULL;
    ArgParser *theme_set_color = theme != NULL ? ap_new_cmd(theme, "set-color") : NULL;
    ArgParser *audio = ap_new_cmd(root, "audio");
    ArgParser *audio_enabled = audio != NULL ? ap_new_cmd(audio, "enabled") : NULL;
    ArgParser *audio_volume = audio != NULL ? ap_new_cmd(audio, "volume") : NULL;
    ArgParser *audio_output = audio != NULL ? ap_new_cmd(audio, "output") : NULL;
    ArgParser *audio_microphone = audio != NULL ? ap_new_cmd(audio, "microphone") : NULL;
    ArgParser *mobile = ap_new_cmd(root, "mobile");
    ArgParser *led = ap_new_cmd(root, "led");
    ArgParser *usb = ap_new_cmd(root, "usb");
    ArgParser *usb_mode = usb != NULL ? ap_new_cmd(usb, "mode") : NULL;
    ArgParser *usb_host = usb != NULL ? ap_new_cmd(usb, "host") : NULL;
    ArgParser *usb_type = usb != NULL ? ap_new_cmd(usb, "type") : NULL;
    ArgParser *parsers[] = {
        system,
        clock,
        show,
        sync,
        ntp,
        timezone,
        dst,
        format,
        set,
        startup,
        startup_add,
        startup_remove,
        startup_up,
        startup_down,
        instant_boot,
        instant_boot_toggle,
        wifi_startup,
        wifi_startup_toggle,
        display,
        display_buffered,
        display_brightness,
        display_dim,
        display_rotation,
        display_full_refresh,
        display_dither,
        display_keyboard_light,
        display_sleep,
        display_text_size,
        theme,
        theme_list,
        theme_set,
        theme_get,
        theme_set_color,
        audio,
        audio_enabled,
        audio_volume,
        audio_output,
        audio_microphone,
        mobile,
        led,
        usb,
        usb_mode,
        usb_host,
        usb_type,
    };
    for (size_t i = 0; i < sizeof(parsers) / sizeof(parsers[0]); ++i) {
        if (parsers[i] == NULL) {
            ap_free(root);
            return BRUCE_ERR_NO_MEMORY;
        }
    }

    ap_set_helptext(system, "Configure system settings.");
    ap_set_helptext(clock, "Configure the system clock and local-time display.");
    ap_set_helptext(show, "Show clock configuration and local time.");
    ap_set_helptext(sync, "Synchronize the clock from NTP now.");
    ap_set_helptext(ntp, "Enable or disable automatic NTP updates.");
    ap_add_optional_arg(ntp, "state", "on or off (required outside GUI mode)");
    ap_set_helptext(timezone, "Set the local UTC offset.");
    ap_add_optional_arg(timezone, "offset", "UTC offset from -12 to +14 (required outside GUI mode)");
    ap_unknown_options_as_args(timezone);
    ap_set_helptext(dst, "Enable or disable daylight savings.");
    ap_add_optional_arg(dst, "state", "on or off (required outside GUI mode)");
    ap_set_helptext(format, "Select 12-hour or 24-hour display.");
    ap_add_optional_arg(format, "hours", "12 or 24 (required outside GUI mode)");
    ap_set_helptext(set, "Set local date and time manually.");
    ap_add_optional_arg(set, "date", "Date as YYYY-MM-DD (required outside GUI mode)");
    ap_add_optional_arg(set, "time", "Time as HH:MM:SS (required outside GUI mode)");
    ap_set_helptext(startup, "Manage applications launched during boot.");
    ap_set_helptext(startup_add, "Append an application command to the startup list.");
    ap_add_required_arg(startup_add, "name", "Application name or quoted command line");
    ap_set_helptext(startup_remove, "Remove an application command from the startup list.");
    ap_add_required_arg(startup_remove, "name", "Application name or quoted command line");
    ap_set_helptext(startup_up, "Move an application one slot earlier in the startup list.");
    ap_add_required_arg(startup_up, "name", "Application name or quoted command line");
    ap_set_helptext(startup_down, "Move an application one slot later in the startup list.");
    ap_add_required_arg(startup_down, "name", "Application name or quoted command line");
    ap_set_helptext(instant_boot, "Skip the boot animation for a faster startup.");
    ap_add_optional_arg(instant_boot, "state", "on or off (required outside GUI mode)");
    ap_set_helptext(instant_boot_toggle, "Toggle instant boot on or off.");
    ap_set_helptext(wifi_startup, "Connect to Wi-Fi automatically at boot.");
    ap_add_optional_arg(wifi_startup, "state", "on or off (required outside GUI mode)");
    ap_set_helptext(wifi_startup_toggle, "Toggle Wi-Fi on startup on or off.");
    ap_set_helptext(display, "Configure display rendering.");
    ap_set_helptext(display_buffered, "Enable smooth buffered rendering or direct low-memory drawing.");
    ap_add_optional_arg(display_buffered, "state", "on or off");
    ap_set_helptext(display_brightness, "Set the backlight brightness.");
    ap_add_optional_arg(display_brightness, "percent", "0 to 100 (required outside GUI mode)");
    ap_set_helptext(display_dim, "Set the idle time before the display dims.");
    ap_add_optional_arg(display_dim, "seconds", "0 to 60, 0 = off (required outside GUI mode)");
    ap_set_helptext(display_rotation, "Set the display orientation.");
    ap_add_optional_arg(display_rotation, "degrees", "0, 90, 180, or 270 (required outside GUI mode)");
    ap_set_helptext(display_full_refresh, "E-paper: partial updates between full refreshes.");
    ap_add_optional_arg(display_full_refresh, "updates", "0 to 1000, 0 = never");
    ap_set_helptext(display_dither, "E-paper: how grays and colors become black and white dots.");
    ap_set_helptext(display_sleep, "Suspend after this long without input.");
    ap_add_optional_arg(display_sleep, "seconds", "0 (never) to 3600");
    ap_set_helptext(display_text_size, "Scale the system UI's text, rows and bars.");
    ap_add_optional_arg(display_text_size, "scale", "1 to 4");
    ap_set_helptext(display_keyboard_light, "Set the keyboard backlight.");
    ap_add_optional_arg(display_keyboard_light, "percent", "0 (off) to 100");
    ap_add_optional_arg(display_dither, "mode", "threshold, bayer2, bayer4, noise, blue-noise, atkinson, or toggle (next one)");
    ap_set_helptext(theme, "Select or inspect the UI color theme.");
    ap_set_helptext(theme_list, "List available theme presets.");
    ap_set_helptext(theme_set, "Apply a named theme preset (see 'theme list').");
    ap_add_required_arg(theme_set, "name", "Preset name, e.g. Dracula or \"Dark Gray\"");
    ap_set_helptext(theme_get, "Show the ten active theme colors as RGB565 hex.");
    ap_set_helptext(theme_set_color, "Set one theme color role directly.");
    ap_add_required_arg(
        theme_set_color,
        "role",
        "primary, secondary, background, surface, text, textMuted, border, success, warning, or error"
    );
    ap_add_required_arg(theme_set_color, "color", "RGB or RRGGBB hex, with or without '#'");
    ap_set_helptext(audio, "Configure audio (sound) settings.");
    ap_set_helptext(audio_enabled, "Enable or disable sound.");
    ap_add_optional_arg(audio_enabled, "state", "on or off (required outside GUI mode)");
    ap_set_helptext(audio_volume, "Set the sound volume.");
    ap_add_optional_arg(audio_volume, "percent", "0 to 100 (required outside GUI mode)");
    ap_set_helptext(audio_output, "List the speakers or select one.");
    ap_add_optional_arg(audio_output, "number", "Number in the list");
    ap_set_helptext(audio_microphone, "List the microphones or select one.");
    ap_add_optional_arg(audio_microphone, "number", "Number in the list");
    ap_set_helptext(mobile, "Mobile data: data on|off, apn <name> (none: automatic).");
    ap_add_optional_arg(mobile, "setting", "data or apn");
    ap_add_optional_arg(mobile, "value", "on/off, or the APN");
    ap_set_helptext(led, "RGB LEDs: enabled, color, effect, speed, direction or brightness.");
    ap_add_optional_arg(led, "setting", "enabled, color, effect, speed, direction or brightness");
    ap_add_optional_arg(
        led, "value", "on/off, RRGGBB or a preset, effect number or name, 1-10, encoder or rotation, cw/ccw, 0-100"
    );
    ap_set_helptext(usb, "Show the USB mode.");
    ap_set_helptext(usb_mode, "Switch the USB port's mode now and at boot (host: now only).");
    ap_add_optional_arg(usb_mode, "name", "console, host, drive, mtp or hid");
    ap_set_helptext(usb_host, "Power the USB port and take input from a USB keyboard or mouse (USB mode host).");
    ap_add_optional_arg(usb_host, "state", "on (default) or off");
    ap_set_helptext(usb_type, "Type text on the computer, in USB mode hid.");
    ap_add_optional_arg(usb_type, "text", "the text; quote it if it has spaces");

    if (!ap_parse(root, argc, argv)) {
        ap_status_t status = ap_get_status(root);
        ap_free(root);
        if (status == AP_STATUS_HELP || status == AP_STATUS_VERSION) return BRUCE_OK;
        return status == AP_STATUS_NO_MEMORY ? BRUCE_ERR_NO_MEMORY : BRUCE_ERR_INVALID_ARGUMENT;
    }

    ArgParser *root_action = ap_get_cmd_parser(root);
    bool clock_hierarchy = root_action == system && ap_get_cmd_parser(system) == clock;
    bool startup_hierarchy = root_action == system && ap_get_cmd_parser(system) == startup;
    bool instant_boot_hierarchy = root_action == system && ap_get_cmd_parser(system) == instant_boot;
    bool wifi_startup_hierarchy = root_action == system && ap_get_cmd_parser(system) == wifi_startup;
    bool display_hierarchy = root_action == display;
    bool theme_hierarchy = root_action == theme;
    bool audio_hierarchy = root_action == audio;
    bool mobile_hierarchy = root_action == mobile;
    bool led_hierarchy = root_action == led;
    bool usb_hierarchy = root_action == usb;
    bool gui = runtime__is_gui_requested();
    int result;
    if (clock_hierarchy) {
        result = gui ? config_app__clock_gui()
                     : config_app__clock_cli(clock, show, sync, ntp, timezone, dst, format, set);
    } else if (startup_hierarchy) {
        result = gui ? config_app__startup_gui()
                     : config_app__startup_cli(startup, startup_add, startup_remove, startup_up, startup_down);
    } else if (instant_boot_hierarchy) {
        result = gui ? config_app__instant_boot_gui() : config_app__instant_boot_cli(instant_boot, instant_boot_toggle);
    } else if (wifi_startup_hierarchy) {
        result = gui ? config_app__wifi_startup_gui() : config_app__wifi_startup_cli(wifi_startup, wifi_startup_toggle);
    } else if (usb_hierarchy) {
        ArgParser *usb_action = ap_get_cmd_parser(usb);
        bool usb_command = usb_action == usb_type || (usb_action == usb_mode && ap_get_arg(usb_mode, "name") != NULL) ||
                           (usb_action == usb_host && ap_get_arg(usb_host, "state") != NULL);
        result = gui && !usb_command ? config_app__usb_gui() : config_app__usb_cli(usb, usb_mode, usb_host, usb_type);
    } else if (led_hierarchy) {
        result = gui && ap_get_arg(led, "setting") == NULL ? config_app__led_gui() : config_app__led_cli(led);
    } else if (mobile_hierarchy) {
        result = gui ? config_app__mobile_gui() : config_app__mobile_cli(mobile);
    } else if (audio_hierarchy) {
        result = gui ? config_app__audio_gui() : config_app__audio_cli(
                           audio, audio_enabled, audio_volume, audio_output, audio_microphone
                       );
    } else if (display_hierarchy) {
        result = gui ? config_app__display_gui()
                     : config_app__display_cli(
                           display, display_buffered, display_brightness, display_dim, display_rotation,
                           display_full_refresh, display_dither, display_keyboard_light,
                           display_sleep, display_text_size
                       );
    } else if (theme_hierarchy) {
        ArgParser *theme_action = ap_get_cmd_parser(theme);
        if (theme_action == NULL) result = gui ? config_app__theme_gui() : config_app__theme_show_colors();
        else if (theme_action == theme_list) result = config_app__theme_list_cli();
        else if (theme_action == theme_get) result = config_app__theme_show_colors();
        else if (theme_action == theme_set) result = config_app__theme_set_cli(ap_get_arg(theme_set, "name"));
        else if (theme_action == theme_set_color) {
            result = config_app__theme_set_color_cli(
                ap_get_arg(theme_set_color, "role"), ap_get_arg(theme_set_color, "color")
            );
        } else result = BRUCE_ERR_INVALID_ARGUMENT;
    } else {
        result = BRUCE_ERR_INVALID_ARGUMENT;
    }
    ap_free(root);
    return result;
}
