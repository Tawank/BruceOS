#include "gps_app.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/dialog.h"
#include "core_sdk/gps.h"
#include "core_sdk/process.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/storage.h"

static const char s_header[] =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<gpx version=\"1.1\" creator=\"BruceOS\" xmlns=\"http://www.topografix.com/GPX/1/1\">\n"
    "  <metadata><name>Bruce GPS Tracker</name></metadata>\n"
    "  <trk><name>Bruce Route</name><trkseg>\n";
static const char s_footer[] = "  </trkseg></trk>\n</gpx>\n";

static bruce_result_t gps_tracker__write(bruce_file_id_t file, const char *data) {
    size_t written = 0;
    size_t length = strlen(data);
    bruce_result_t result = storage__write(file, data, length, &written);
    return result == BRUCE_OK && written != length ? BRUCE_ERR_IO : result;
}

static bruce_result_t gps_tracker__open(
    const bruce_gps_fix_t *fix, char *path, char *partial, bruce_file_id_t *out
) {
    const char *folder = "/sdcard/BruceGPS";
    bruce_result_t result = storage__mkdir(folder);
    if (result != BRUCE_OK) {
        folder = "/BruceGPS";
        result = storage__mkdir(folder);
        if (result != BRUCE_OK) return result;
    }

    char stamp[24];
    if (fix->time_valid) {
        const bruce_clock_datetime_t *utc = &fix->utc;
        snprintf(stamp, sizeof(stamp), "%02u%02u%02u_%02u%02u%02u",
                 utc->year % 100u, (unsigned)utc->month, (unsigned)utc->day,
                 (unsigned)utc->hour, (unsigned)utc->minute, (unsigned)utc->second);
    } else {
        snprintf(stamp, sizeof(stamp), "track_%llu", (unsigned long long)runtime__now());
    }

    for (unsigned suffix = 0; suffix < 100; ++suffix) {
        char name[64];
        if (suffix == 0) snprintf(name, sizeof(name), "%s_gps_tracker.gpx", stamp);
        else snprintf(name, sizeof(name), "%s_%u_gps_tracker.gpx", stamp, suffix);
        snprintf(path, BRUCE_STORAGE_PATH_MAX, "%s/%s", folder, name);
        snprintf(partial, BRUCE_STORAGE_PATH_MAX, "%s/%s.part", folder, name);
        bool exists = false;
        result = storage__exists(path, &exists);
        if (result != BRUCE_OK) return result;
        if (exists) continue;
        result = storage__exists(partial, &exists);
        if (result != BRUCE_OK) return result;
        if (!exists) return storage__open(partial, BRUCE_STORAGE_OPEN_WRITE | BRUCE_STORAGE_OPEN_CREATE, out);
    }
    return BRUCE_ERR_ALREADY_EXISTS;
}

static bruce_result_t gps_tracker__point(bruce_file_id_t file, const bruce_gps_fix_t *fix) {
    char point[256];
    int length = snprintf(
        point, sizeof(point),
        "    <trkpt lat=\"%.6f\" lon=\"%.6f\">\n"
        "      <ele>%.2f</ele><sym>Waypoint</sym><sat>%u</sat><hdop>%.2f</hdop>\n"
        "    </trkpt>\n",
        fix->latitude, fix->longitude, (double)fix->altitude_m, (unsigned)fix->satellites, (double)fix->hdop
    );
    if (length < 0 || (size_t)length >= sizeof(point)) return BRUCE_ERR_INVALID_ARGUMENT;
    return gps_tracker__write(file, point);
}

static bruce_result_t gps_tracker__refresh(void *context, bool *complete) {
    const uint64_t *deadline = context;
    *complete = runtime__now() >= *deadline;
    return BRUCE_OK;
}

static bruce_result_t gps_tracker__wait(bool gui, const bruce_gps_fix_t *fix, size_t points, bool keep_input) {
    if (!gui) return runtime__sleep(GPS_APP__INTERVAL_MS);

    char status[48];
    if (fix->receiving && fix->fix && fix->age_ms <= GPS_APP__MAX_FIX_AGE_MS)
        snprintf(status, sizeof(status), "%zu points, %u sats", points, (unsigned)fix->satellites);
    else snprintf(status, sizeof(status), "%s", fix->receiving ? "Waiting for GPS fix" : "Waiting for GPS data");

    const bruce_dialog_choice_t stop = {.label = points > 0 ? "Stop and save" : "Back"};
    uint64_t deadline = runtime__now() + GPS_APP__INTERVAL_MS;
    bool refresh = false;
    const bruce_dialog_options_t options = {
        .style = BRUCE_DIALOG_STYLE_WINDOW,
        .poll = gps_tracker__refresh,
        .poll_context = &deadline,
        .poll_interval_ms = GPS_APP__INTERVAL_MS,
        .out_poll_complete = &refresh,
        .keep_input = keep_input,
    };
    size_t selected = 0;
    bruce_result_t result = dialog__choice_ex("GPS Tracker", status, &stop, 1, &selected, &options);
    return result == BRUCE_OK && !refresh ? BRUCE_ERR_CANCELLED : result;
}

static void gps_tracker__report(bool gui, bruce_dialog_kind_t kind, const char *message) {
    if (gui) (void)dialog__message(kind, "GPS Tracker", message);
    else stdio__printf("%s\n", message);
}

int gps_tracker_app__run(int argc, char **argv) {
    bool gui = runtime__is_gui_requested();
    if (argc > 1) {
        stdio__printf("Usage: gps tracker\nRecords a GPX track until stopped.\n");
        return argc == 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)
                   ? BRUCE_OK : BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (!gps__is_available()) {
        gps_tracker__report(gui, BRUCE_DIALOG_INFO, "This board has no GPS receiver");
        return BRUCE_ERR_UNSUPPORTED;
    }

    if (!gui) stdio__printf("Waiting for GPS fix. Press Ctrl-C to stop.\n");
    bruce_file_id_t file = BRUCE_FILE_ID_INVALID;
    char path[BRUCE_STORAGE_PATH_MAX] = "", partial[BRUCE_STORAGE_PATH_MAX] = "";
    size_t points = 0;
    uint64_t previous_fix = 0;
    bool keep_input = false;
    bool write_failed = false;
    bruce_result_t result = BRUCE_OK;
    while (process__current_signal() == 0) {
        bruce_gps_fix_t fix;
        result = gps__read(&fix);
        if (result != BRUCE_OK) break;
        uint64_t sample = runtime__now() - fix.age_ms;
        if (fix.receiving && fix.fix && fix.age_ms <= GPS_APP__MAX_FIX_AGE_MS &&
            (points == 0 || sample > previous_fix + GPS_APP__INTERVAL_MS / 2)) {
            if (file == BRUCE_FILE_ID_INVALID) {
                result = gps_tracker__open(&fix, path, partial, &file);
                if (result != BRUCE_OK) break;
                result = gps_tracker__write(file, s_header);
            }
            if (result == BRUCE_OK) result = gps_tracker__point(file, &fix);
            if (result != BRUCE_OK) {
                write_failed = true;
                break;
            }
            previous_fix = sample;
            ++points;
        }
        result = gps_tracker__wait(gui, &fix, points, keep_input);
        if (result == BRUCE_ERR_CANCELLED) {
            result = BRUCE_OK;
            break;
        }
        if (result != BRUCE_OK) break;
        keep_input = true;
    }

    if (file != BRUCE_FILE_ID_INVALID) {
        bruce_result_t saved = write_failed ? result : gps_tracker__write(file, s_footer);
        bruce_result_t closed = storage__close(file);
        if (saved == BRUCE_OK) saved = closed;
        if (saved == BRUCE_OK) saved = storage__rename(partial, path);
        if (result == BRUCE_OK) result = saved;
        char message[BRUCE_STORAGE_PATH_MAX + 48];
        if (saved == BRUCE_OK) {
            snprintf(message, sizeof(message), "Saved %zu points to %s", points, path);
            gps_tracker__report(gui, BRUCE_DIALOG_INFO, message);
        } else {
            snprintf(message, sizeof(message), "Could not finish GPX. Partial track at %s", partial);
            gps_tracker__report(gui, BRUCE_DIALOG_ERROR, message);
        }
    } else if (result != BRUCE_OK) {
        char message[96];
        snprintf(message, sizeof(message), "Could not record: %s", result__to_string(result));
        gps_tracker__report(gui, BRUCE_DIALOG_ERROR, message);
    }
    return result;
}
