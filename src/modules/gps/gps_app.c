#include "gps_app.h"

#include <stdio.h>
#include <string.h>

#include "core_sdk/dialog.h"
#include "core_sdk/gps.h"
#include "core_sdk/process.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"

static void gps_app__print(const bruce_gps_fix_t *fix) {
    if (!fix->receiving) {
        stdio__printf("No data from the receiver\n");
        return;
    }
    if (fix->fix) {
        stdio__printf(
            "%.6f, %.6f  alt %.0f m  %.1f km/h  sats %u  hdop %.1f", fix->latitude, fix->longitude,
            (double)fix->altitude_m, (double)fix->speed_kmh, fix->satellites, (double)fix->hdop
        );
    } else {
        stdio__printf("Searching, sats %u used, %u in view", fix->satellites, fix->satellites_in_view);
    }
    if (fix->time_valid) {
        stdio__printf(
            "  %04u-%02u-%02u %02u:%02u:%02u UTC", fix->utc.year, fix->utc.month, fix->utc.day, fix->utc.hour,
            fix->utc.minute, fix->utc.second
        );
    }
    stdio__printf("\n");
}

static bruce_result_t gps_app__refresh(void *context, bool *complete) {
    const uint64_t *deadline = context;
    *complete = runtime__now() >= *deadline;
    return BRUCE_OK;
}

static int gps_app__status_gui(void) {
    size_t selected = 0;
    bool keep_input = false;
    while (process__current_signal() == 0) {
        bruce_gps_fix_t fix;
        bruce_result_t result = gps__read(&fix);
        if (result != BRUCE_OK) return result;
        bool positioned = fix.receiving && fix.fix && fix.age_ms <= GPS_APP__MAX_FIX_AGE_MS;
        const char *status = !fix.receiving ? "Waiting for GPS data" : positioned ? "GPS fix" : "Searching for fix";

        char latitude[20] = "-", longitude[20] = "-", speed[20] = "-", altitude[20] = "-";
        char course[20] = "-", hdop[16] = "-", satellites[16] = "-", utc[16] = "-";
        if (positioned) {
            snprintf(latitude, sizeof(latitude), "%.6f", fix.latitude);
            snprintf(longitude, sizeof(longitude), "%.6f", fix.longitude);
            snprintf(speed, sizeof(speed), "%.1f km/h", (double)fix.speed_kmh);
            snprintf(altitude, sizeof(altitude), "%.1f m", (double)fix.altitude_m);
            snprintf(course, sizeof(course), "%.0f deg", (double)fix.course_deg);
            snprintf(hdop, sizeof(hdop), "%.1f", (double)fix.hdop);
        }
        if (fix.receiving) {
            snprintf(satellites, sizeof(satellites), "%u / %u", positioned ? (unsigned)fix.satellites : 0u,
                     (unsigned)fix.satellites_in_view);
        }
        if (fix.receiving && fix.time_valid) {
            snprintf(utc, sizeof(utc), "%02u:%02u:%02u", (unsigned)fix.utc.hour,
                     (unsigned)fix.utc.minute, (unsigned)fix.utc.second);
        }
        const bruce_dialog_choice_t choices[] = {
            {.label = "Satellites used / seen", .right_text = satellites},
            {.label = "Latitude", .right_text = latitude},
            {.label = "Longitude", .right_text = longitude},
            {.label = "Speed", .right_text = speed},
            {.label = "Altitude", .right_text = altitude},
            {.label = "Course", .right_text = course},
            {.label = "HDOP", .right_text = hdop},
            {.label = "UTC time", .right_text = utc},
            {.label = "Back", .value = "back"},
        };
        uint64_t deadline = runtime__now() + GPS_APP__INTERVAL_MS;
        bool refreshed = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = gps_app__refresh,
            .poll_context = &deadline,
            .poll_interval_ms = GPS_APP__INTERVAL_MS,
            .out_poll_complete = &refreshed,
            .keep_input = keep_input,
        };
        result = dialog__choice_ex("GPS Status", status, choices, sizeof(choices) / sizeof(choices[0]),
                                   &selected, &options);
        if (result == BRUCE_ERR_CANCELLED) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (!refreshed && choices[selected].value != NULL) break;
        keep_input = true;
    }
    return BRUCE_OK;
}

int gps_app_main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "tracker") == 0) return gps_tracker_app__run(argc - 1, argv + 1);

    if (argc > 1 && !(argc == 2 && strcmp(argv[1], "status") == 0)) {
        stdio__printf("Usage: gps [status|tracker]\nShows live receiver status or records a GPX track.\n");
        return argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)
                   ? BRUCE_OK : BRUCE_ERR_INVALID_ARGUMENT;
    }
    bool gui = runtime__is_gui_requested();
    if (!gps__is_available()) {
        if (gui) (void)dialog__message(BRUCE_DIALOG_INFO, "GPS Status", "This board has no GPS receiver");
        else stdio__printf("This board has no GPS receiver\n");
        return BRUCE_ERR_UNSUPPORTED;
    }
    if (gui) return gps_app__status_gui();

    while (process__current_signal() == 0) {
        bruce_gps_fix_t fix;
        bruce_result_t result = gps__read(&fix);
        if (result != BRUCE_OK) return result;
        gps_app__print(&fix);
        if (runtime__sleep(GPS_APP__INTERVAL_MS) != BRUCE_OK) break;
    }
    return BRUCE_OK;
}
