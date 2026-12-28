#include "wifi_scan.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "core_sdk/config.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/input.h"
#include "core_sdk/process.h"
#include "core_sdk/stdio.h"
#include "core_sdk/tty.h"
#include "core_sdk/wifi.h"

#include "wifi_app_common.h"

/* Networks a single scan can hold on screen at once, and the width of one
 * formatted row ("<ssid> <rssi> dBm [<tag>]"). */
#define WIFI_SCAN_GUI_MAX 24
#define WIFI_SCAN_ROW_TEXT 40
/* Mirrors CONFIG__WIFI_PASSWORD_MAX_LEN (core/config/config.h) -- same
 * rationale as WIFI_APP_CONNECT_TIMEOUT_MS (wifi_app_common.h): no public
 * accessor, so this is just the buffer's upper bound. */
#define WIFI_SCAN_PASSWORD_MAX 64
/* wifi_ap_record_t.authmode is copied straight through by wifi__scan() (see
 * core/wifi/wifi_common.c). WIFI_AUTH_OPEN is 0 in every ESP-IDF
 * wifi_auth_mode_t Bruce targets, and wifi__network_t exposes only the raw
 * byte (no public enum), so that's the value checked here. */
#define WIFI_SCAN_AUTH_OPEN 0u
#define WIFI_SCAN_POLL_INTERVAL_MS 100u

/* Maps an RSSI reading to one of the four wifi-strength icons (1=weakest,
 * 4=strongest), in the locked variant for secured networks -- thresholds
 * follow the common -55/-67/-78 dBm cutoffs used for signal-bar displays. */
static const char *wifi_scan__strength_icon(int8_t rssi, bool secured) {
    static const char *const open_icons[4] = {
        "wifi-strength-1", "wifi-strength-2", "wifi-strength-3", "wifi-strength-4"
    };
    static const char *const lock_icons[4] = {
        "wifi-strength-1-lock", "wifi-strength-2-lock", "wifi-strength-3-lock", "wifi-strength-4-lock"
    };
    int bars = rssi >= -55 ? 4 : rssi >= -67 ? 3 : rssi >= -78 ? 2 : 1;
    return (secured ? lock_icons : open_icons)[bars - 1];
}

/* wifi_ap_record_t.authmode values (ESP-IDF's wifi_auth_mode_t) mapped to the
 * short label shown in the scan list -- see WIFI_SCAN_AUTH_OPEN's doc comment
 * above for why this reads the raw byte instead of the enum. Kept to <= 7
 * chars so a row (WIFI_SCAN_ROW_TEXT bytes) never truncates the closing "]". */
static const char *wifi_scan__security_label(uint8_t authmode) {
    switch (authmode) {
        case 1: return "WEP";      /* WIFI_AUTH_WEP */
        case 2: return "WPA";      /* WIFI_AUTH_WPA_PSK */
        case 3: return "WPA2";     /* WIFI_AUTH_WPA2_PSK */
        case 4: return "WPA/2";    /* WIFI_AUTH_WPA_WPA2_PSK (mixed) */
        case 5: return "WPA2E";    /* WIFI_AUTH_WPA2_ENTERPRISE */
        case 6: return "WPA3";     /* WIFI_AUTH_WPA3_PSK */
        case 7: return "WPA2/3";   /* WIFI_AUTH_WPA2_WPA3_PSK (mixed) */
        case 8: return "WAPI";     /* WIFI_AUTH_WAPI_PSK */
        case 9: return "OWE";      /* WIFI_AUTH_OWE */
        default: return "secured"; /* newer/uncommon mode; still locked */
    }
}

static const char *wifi_scan__band(uint8_t channel) { return channel <= 14 ? "2.4" : "5"; }

/* ESP-IDF scan records expose no advertised or negotiated link rate, so this
 * deliberately prints only fields the scan can report on every terminal. */
int wifi_scan__list(void) {
    wifi__network_t networks[32];
    int count = wifi__scan(networks, sizeof(networks) / sizeof(networks[0]));
    if (count < 0) return -1;

    bool interactive = tty__isatty();
    if (interactive) {
        stdio__printf("%-18s %-3s %-3s %4s %s\n", "SSID", "BND", "CHN", "RSSI", "AUTH");
    } else {
        /* Captured pipeline output stays machine-readable: `cut -f 4`
         * selects RSSI after `wifi scan | grep NAME`. */
        stdio__printf("%-18s\t%s\t%s\t%s\t%s\n", "SSID", "BND", "CHN", "RSSI", "AUTH");
    }
    for (int i = 0; i < count; ++i) {
        const wifi__network_t *network = &networks[i];
        const char *auth =
            network->authmode == WIFI_SCAN_AUTH_OPEN ? "OPEN" : wifi_scan__security_label(network->authmode);
        if (interactive) {
            stdio__printf(
                "%-18.18s %-3s %-3u %4d %s\n",
                network->ssid,
                wifi_scan__band(network->channel),
                network->channel,
                network->rssi,
                auth
            );
        } else {
            stdio__printf(
                "%-18.18s\t%s\t%u\t%d\t%s\n",
                network->ssid,
                wifi_scan__band(network->channel),
                network->channel,
                network->rssi,
                auth
            );
        }
    }
    return 0;
}

/* "<ssid> <rssi> dBm [<tag>]", tag naming what selecting the row will do:
 * "open" connects straight away, "saved" reuses the stored password (still
 * editable), the security label (e.g. "WPA2") prompts for a new one. */
static void wifi_scan__format_row(const wifi__network_t *net, bool known, char *out, size_t capacity) {
    const char *tag = net->authmode == WIFI_SCAN_AUTH_OPEN
                          ? "open"
                          : (known ? "saved" : wifi_scan__security_label(net->authmode));
    snprintf(out, capacity, "%-20.20s %4d dBm [%s]", net->ssid, (int)net->rssi, tag);
}

/* Prompts for a password when the network is secured (pre-filled with the
 * saved one, if any, so confirming as-is just reuses it), connects, and
 * saves the credential on success -- the same save "wifi connect <ssid>
 * <password>" does. Open networks skip the prompt and connect with an empty
 * password. */
static void wifi_scan__connect(const wifi__network_t *net) {
    char password[WIFI_SCAN_PASSWORD_MAX + 1] = {0};
    if (net->authmode != WIFI_SCAN_AUTH_OPEN) {
        const bruce_config_wifi_credential_t *known = config__find_wifi_credential(net->ssid);
        const char *initial = known != NULL && known->password != NULL ? known->password : "";
        if (dialog__text_input("Wi-Fi password", net->ssid, initial, true, password, sizeof(password)) !=
            BRUCE_OK) {
            return; /* cancelled */
        }
    }

    bruce_result_t result = wifi__connect(net->ssid, password, WIFI_APP_CONNECT_TIMEOUT_MS);
    char message[BRUCE_WIFI_SSID_MAX_LEN + 32];
    if (result == BRUCE_OK) {
        (void)config__add_or_update_wifi_credential(net->ssid, password);
        snprintf(message, sizeof(message), "Connected to %s", net->ssid);
        (void)dialog__message(BRUCE_DIALOG_SUCCESS, "Wi-Fi", message);
    } else {
        snprintf(message, sizeof(message), "%s: %s", net->ssid, wifi_app__result_label(result));
        (void)dialog__message(BRUCE_DIALOG_ERROR, "Wi-Fi", message);
    }
}

typedef struct {
    wifi__network_t *networks;
    size_t capacity;
    int result;
    bool active;
} wifi_scan_poll_t;

static bruce_result_t wifi_scan__poll(void *context, bool *out_complete) {
    wifi_scan_poll_t *scan = context;
    scan->result = wifi__scan_poll(scan->networks, scan->capacity, 0);
    if (scan->result == BRUCE_ERR_TIMEOUT) { return BRUCE_OK; }
    scan->active = false;
    *out_complete = true;
    return BRUCE_OK;
}

static void wifi_scan__cancel(void *context) {
    wifi_scan_poll_t *scan = context;
    if (!scan->active) return;
    /* Told apart from a genuine Back the same way: a Back press can only
     * ever have been read while still in the foreground, so still being
     * BACKGROUND right now means this cleanup is running because foreground
     * was lost, not because the user asked to stop. Leave the radio scan
     * running so wifi_scan__round()'s retry can rejoin the same round once
     * foreground returns. */
    bruce_process_snapshot_t snapshot;
    bruce_process_id_t self = process__current_id();
    if (self != BRUCE_PROCESS_ID_INVALID && process__snapshot(self, &snapshot) == BRUCE_OK &&
        snapshot.state == BRUCE_PROCESS_BACKGROUND) {
        return;
    }
    (void)wifi__scan_cancel();
}

/* Presents the scan as a live choice dialog instead of blocking on one long
 * scan wait. Back and the Back row leave through dialog cleanup, which aborts
 * only a scan that has not already completed. */
static int wifi_scan__round(wifi__network_t *networks, size_t capacity) {
    bruce_result_t start = wifi__scan_start();
    if (start != BRUCE_OK) return (int)start;
    wifi_scan_poll_t scan = {
        .networks = networks, .capacity = capacity, .result = BRUCE_ERR_TIMEOUT, .active = true
    };
    const bruce_dialog_choice_t choices[] = {
        {.label = "Back", .value = "back"},
    };
    for (;;) {
        size_t selected = 0;
        bool complete = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = wifi_scan__poll,
            .poll_context = &scan,
            .poll_interval_ms = WIFI_SCAN_POLL_INTERVAL_MS,
            .poll_cleanup = wifi_scan__cancel,
            .out_poll_complete = &complete,
        };
        bruce_result_t dialog_result = dialog__choice_ex(
            "WiFi Scanning...", NULL, choices, sizeof(choices) / sizeof(choices[0]), &selected, &options
        );
        if (dialog_result == BRUCE_ERR_CANCELLED && scan.active && display__await_redraw()) {
            (void)input__flush();
            continue;
        }
        if (dialog_result == BRUCE_ERR_CANCELLED || (dialog_result == BRUCE_OK && !complete)) {
            return BRUCE_ERR_CANCELLED;
        }
        if (dialog_result != BRUCE_OK) return (int)dialog_result;
        return scan.result;
    }
}

int wifi_scan__gui(void) {
    for (;;) {
        wifi__network_t networks[WIFI_SCAN_GUI_MAX];
        int count = wifi_scan__round(networks, WIFI_SCAN_GUI_MAX);
        if (count == BRUCE_ERR_CANCELLED) return 0;
        if (count < 0) {
            (void)dialog__message(BRUCE_DIALOG_ERROR, "Wi-Fi scan", "Scan failed.");
            return -1;
        }

        /* Hidden networks (blank SSID) are left out -- there is nothing to
         * select or connect to by name. */
        int visible = 0;
        for (int i = 0; i < count; ++i) {
            if (networks[i].ssid[0] == '\0') continue;
            if (visible != i) networks[visible] = networks[i];
            visible++;
        }
        count = visible;

        char rows[WIFI_SCAN_GUI_MAX][WIFI_SCAN_ROW_TEXT];
        bruce_dialog_choice_t choices[WIFI_SCAN_GUI_MAX + 2] = {0};
        for (int i = 0; i < count; ++i) {
            bool known = config__find_wifi_credential(networks[i].ssid) != NULL;
            wifi_scan__format_row(&networks[i], known, rows[i], sizeof(rows[i]));
            choices[i].label = rows[i];
            choices[i].value = rows[i];
            choices[i].icon_name =
                wifi_scan__strength_icon(networks[i].rssi, networks[i].authmode != WIFI_SCAN_AUTH_OPEN);
            choices[i].right_text = NULL;
        }
        size_t rescan_index = (size_t)count;
        size_t back_index = rescan_index + 1;
        choices[rescan_index].label = "Rescan";
        choices[rescan_index].value = "rescan";
        choices[rescan_index].icon_name = NULL;
        choices[rescan_index].right_text = NULL;
        choices[back_index].label = "Back";
        choices[back_index].value = "back";
        choices[back_index].icon_name = NULL;
        choices[back_index].right_text = NULL;

        char subtitle[32];
        if (count == 0) snprintf(subtitle, sizeof(subtitle), "Wi-Fi No networks found");
        else snprintf(subtitle, sizeof(subtitle), "Wi-Fi %d network%s found", count, count == 1 ? "" : "s");

        wifi_app__notify("wifi", "Wi-Fi scan ended", NULL, 1000);
        size_t selected = 0;
        bruce_result_t result;
        do {
            result = dialog__choice_ex(subtitle, NULL, choices, back_index + 1, &selected, BRUCE_DIALOG_WINDOW);
        } while (result == BRUCE_ERR_CANCELLED && display__await_redraw());
        if (result == BRUCE_ERR_CANCELLED) return 0;
        if (result != BRUCE_OK) return -1;
        if (strcmp(choices[selected].value, "back") == 0) return 0;
        if (strcmp(choices[selected].value, "rescan") == 0) continue;

        wifi_scan__connect(&networks[selected]);
    }
}
