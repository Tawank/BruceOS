#include "wifi_app.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "args.h"
#include "core_sdk/config.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/wifi.h"

#include "wifi_app_common.h"
#include "wifi_beacon.h"
#include "wifi_scan.h"

/* The "wifi" command. This file owns the argument tree and the station/
 * access-point connection subcommands; the two heavier front ends live
 * beside it -- the scan list and picker in wifi_scan.c, the beacon broadcast
 * in wifi_beacon.c -- and shared notification wording in wifi_app_common.c.
 * Every subcommand builds straight on core_sdk/wifi.h. */

/* wifi__connect_known() may try several saved networks in turn (one
 * wifi__connect() attempt each), so give its "Connecting..." banner more
 * headroom than a single explicit connect gets. */
#define WIFI_APP_KNOWN_CONNECT_BANNER_MS 20000u

/* Rapid toggle requests can start overlapping app tasks. Only one toggle may
 * decide and change the radio state at a time. */
static bool s_wifi_app_toggle_in_progress;

/* Announces the start of a connect attempt. Kept as its own push (rather
 * than folded into the result notification) so the user sees the attempt
 * start, not just its outcome -- notifications are last-writer-wins, so this
 * is replaced by wifi_app_notify_connect_result() the moment
 * wifi__connect()/wifi__connect_known() returns. */
static void wifi_app_notify_connecting(uint32_t banner_duration_ms) {
    wifi_app__notify("wifi", "Wi-Fi", "Connecting...", banner_duration_ms);
}

static void wifi_app_notify_connect_result(bruce_result_t result) {
    if (result == BRUCE_OK) {
        wifi_app__notify("wifi", "Wi-Fi connected", NULL, 3000);
        return;
    }
    wifi_app__notify("wifi-cancel", "Wi-Fi connect failed", wifi_app__result_label(result), 4000);
}

static void wifi_app_notify_ap_starting(void) { wifi_app__notify("access-point", "Wi-Fi AP", "Starting...", 8000); }

static void wifi_app_notify_ap_result(bruce_result_t result) {
    if (result == BRUCE_OK) wifi_app__notify("access-point", "Wi-Fi AP started", NULL, 4000);
    else wifi_app__notify("wifi-cancel", "Wi-Fi AP failed", "It could not start", 4000);
}

static int wifi_app_default(void) {
    wifi_app_notify_connecting(WIFI_APP_KNOWN_CONNECT_BANNER_MS);
    bruce_result_t result = wifi__connect_known();
    wifi_app_notify_connect_result(result);
    return result == BRUCE_OK ? 0 : -1;
}

static int wifi_app_connect(ArgParser *parser) {
    char *ssid = ap_get_arg(parser, "ssid");
    char *password = ap_get_arg(parser, "password");
    if (ssid == NULL && password == NULL) {
        wifi_app_notify_connecting(WIFI_APP_KNOWN_CONNECT_BANNER_MS);
        bruce_result_t result = wifi__connect_known();
        wifi_app_notify_connect_result(result);
        return result == BRUCE_OK ? 0 : -1;
    }
    if (ssid == NULL || password == NULL) {
        stdio__printf("wifi connect requires ssid and password\n");
        return -1;
    }

    wifi_app_notify_connecting(WIFI_APP_CONNECT_TIMEOUT_MS + 3000);
    bruce_result_t result = wifi__connect(ssid, password, WIFI_APP_CONNECT_TIMEOUT_MS);
    wifi_app_notify_connect_result(result);
    if (result != BRUCE_OK) { return -1; }
    return config__add_or_update_wifi_credential(ssid, password) == BRUCE_OK ? 0 : -1;
}

static int wifi_app_ap_info(void) {
    if (!wifi__is_ap_running()) {
        stdio__printf("Wi-Fi AP is not running\n");
        return -1;
    }
    const char *ssid = wifi__get_ap_ssid();
    const char *ip = wifi__get_ap_ip();
    stdio__printf("SSID: %s\nIP: %s\n", ssid != NULL ? ssid : "unknown", ip != NULL ? ip : "unknown");
    return 0;
}

static int wifi_app_status(void) {
    if (wifi__is_connected()) {
        const char *ssid = wifi__get_ssid();
        const char *ip = wifi__get_ip();
        const char *mac = wifi__get_mac();
        stdio__printf(
            "Wi-Fi station: connected\nSSID: %s\nIP: %s\nMAC: %s\n",
            ssid != NULL ? ssid : "unknown",
            ip != NULL ? ip : "unknown",
            mac != NULL ? mac : "unknown"
        );
    } else {
        stdio__printf("Wi-Fi station: disconnected\n");
    }
    if (wifi__is_ap_running()) {
        stdio__printf("Wi-Fi AP: running\n");
        (void)wifi_app_ap_info();
    }
    return 0;
}

static int wifi_app_add(ArgParser *parser) {
    char *ssid = ap_get_arg(parser, "ssid");
    char *password = ap_get_arg(parser, "password");
    return ssid != NULL && password != NULL &&
                   config__add_or_update_wifi_credential(ssid, password) == BRUCE_OK
               ? 0
               : -1;
}

static void wifi_app_add_common_options(ArgParser *parser) {
    ap_add_flag(parser, "gui");
    ap_set_opt_help(parser, "gui", "Use GUI interaction mode");
}

static int wifi_app_ap_start(void) {
    wifi_app_notify_ap_starting();
    bruce_result_t ap_result = wifi__setup_ap();
    wifi_app_notify_ap_result(ap_result);
    return ap_result == BRUCE_OK ? 0 : -1;
}

/* Saved credentials are the fast path. If none of those networks are nearby,
 * GUI users get the same picker as `wifi scan` so they can select and save a
 * visible network instead of unexpectedly starting an AP. */
static int wifi_app_on(void) {
    wifi_app_notify_connecting(WIFI_APP_KNOWN_CONNECT_BANNER_MS);
    bruce_result_t connect_result = wifi__connect_known();
    if (connect_result == BRUCE_OK) {
        wifi_app__notify("wifi", "Wi-Fi connected", NULL, 3000);
        return 0;
    }
    if (connect_result == BRUCE_ERR_NOT_FOUND && runtime__is_gui_requested()) {
        bruce_result_t foreground_result = runtime__to_foreground();
        if (foreground_result != BRUCE_OK) return -1;
        wifi_app__notify("wifi", "Wi-Fi", "Choose a network", 3000);
        return wifi_scan__gui();
    }
    if (connect_result == BRUCE_ERR_NOT_FOUND) {
        stdio__printf("No saved Wi-Fi network is in range. Nearby networks:\n");
        (void)wifi_scan__list();
        stdio__printf("Use `wifi connect <ssid> <password>` to connect.\n");
    } else {
        wifi_app_notify_connect_result(connect_result);
    }
    return -1;
}

static int wifi_app_off(bool whole_radio) {
    bruce_result_t result = whole_radio ? wifi__disconnect() : wifi__disconnect_station();
    wifi_app__notify("wifi-cancel", result == BRUCE_OK ? "Wi-Fi disconnected" : "Wi-Fi disconnect failed",
                     NULL, 3000);
    return result == BRUCE_OK ? 0 : -1;
}

static int wifi_app_ap_stop(void) {
    bruce_result_t result = wifi__stop_ap();
    wifi_app__notify("access-point", result == BRUCE_OK ? "Wi-Fi AP stopped" : "Wi-Fi AP stop failed", NULL, 3000);
    return result == BRUCE_OK ? 0 : -1;
}

static int wifi_app_toggle(void) {
    if (__atomic_exchange_n(&s_wifi_app_toggle_in_progress, true, __ATOMIC_ACQ_REL)) return 0;
    int result = wifi__is_connected() ? wifi_app_off(false) : wifi_app_on();
    __atomic_store_n(&s_wifi_app_toggle_in_progress, false, __ATOMIC_RELEASE);
    return result;
}

int wifi_app_main(int argc, char **argv) {
    ArgParser *root = ap_new_parser();
    if (root == NULL) return -1;
    ap_set_helptext(root, "Manage Wi-Fi station and access-point modes.");
    wifi_app_add_common_options(root);

    ArgParser *on = ap_new_cmd(root, "on");
    ArgParser *off = ap_new_cmd(root, "off disconnect");
    ArgParser *toggle = ap_new_cmd(root, "toggle");
    ArgParser *off_all = ap_new_cmd(root, "off-all");
    ArgParser *add = ap_new_cmd(root, "add");
    ArgParser *ap = ap_new_cmd(root, "ap");
    ArgParser *scan = ap_new_cmd(root, "scan");
    ArgParser *beacon = ap_new_cmd(root, "beacon");
    ArgParser *connect = ap_new_cmd(root, "connect");
    ArgParser *status = ap_new_cmd(root, "status");
    ArgParser *ap_start = ap != NULL ? ap_new_cmd(ap, "start") : NULL;
    ArgParser *ap_stop = ap != NULL ? ap_new_cmd(ap, "stop") : NULL;
    ArgParser *ap_toggle = ap != NULL ? ap_new_cmd(ap, "toggle") : NULL;
    ArgParser *ap_info = ap != NULL ? ap_new_cmd(ap, "info") : NULL;

    ArgParser *commands[] = {
        on,  off,      toggle,  off_all,  add,      ap,      scan,
        beacon, connect, status, ap_start, ap_stop, ap_toggle, ap_info,
    };
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
        if (commands[i] == NULL) {
            ap_free(root);
            return -1;
        }
        wifi_app_add_common_options(commands[i]);
    }

    ap_set_helptext(on, "Connect using saved credentials, or choose a nearby network in GUI mode.");
    ap_set_helptext(off, "Disconnect the Wi-Fi station.");
    ap_set_helptext(off_all, "Stop the Wi-Fi station and access point.");
    ap_set_helptext(toggle, "Toggle the Wi-Fi station.");
    ap_set_helptext(add, "Save a Wi-Fi credential.");
    ap_add_required_arg(add, "ssid", "Network name");
    ap_add_required_arg(add, "password", "Network password");
    ap_unknown_options_as_args(add);
    ap_set_helptext(ap, "Manage access-point mode.");
    ap_set_helptext(ap_start, "Start the configured access point.");
    ap_set_helptext(ap_stop, "Stop the access point.");
    ap_set_helptext(ap_toggle, "Toggle the configured access point.");
    ap_set_helptext(ap_info, "Show access-point status and addresses.");
    ap_set_helptext(scan, "List nearby Wi-Fi networks (interactive picker in GUI mode).");
    ap_set_helptext(
        beacon, "Broadcast fake Wi-Fi beacons for the given SSIDs (a built-in set if none), until stopped."
    );
    ap_allow_extra_args(beacon);
    ap_unknown_options_as_args(beacon);
    ap_set_helptext(connect, "Connect saved credentials or provide a network and password.");
    ap_set_helptext(status, "Show Wi-Fi station and access-point status.");
    ap_add_optional_arg(connect, "ssid", "Network name");
    ap_add_optional_arg(connect, "password", "Network password");
    ap_unknown_options_as_args(connect);

    if (!ap_parse(root, argc, argv)) {
        ap_status_t status = ap_get_status(root);
        ap_free(root);
        return status == AP_STATUS_HELP || status == AP_STATUS_VERSION ? 0 : -1;
    }

    int result = -1;
    ArgParser *command = ap_get_cmd_parser(root);
    if (command == NULL) result = wifi_app_default();
    else if (command == on) result = wifi_app_on();
    else if (command == off || command == off_all) result = wifi_app_off(command == off_all);
    else if (command == toggle) result = wifi_app_toggle();
    else if (command == add) result = wifi_app_add(add);
    else if (command == scan) result = runtime__is_gui_requested() ? wifi_scan__gui() : wifi_scan__list();
    else if (command == beacon) result = wifi_beacon__run(beacon);
    else if (command == connect) result = wifi_app_connect(connect);
    else if (command == status) result = wifi_app_status();
    else if (command == ap) {
        ArgParser *ap_command = ap_get_cmd_parser(ap);
        if (ap_command == ap_start) result = wifi_app_ap_start();
        else if (ap_command == ap_stop) result = wifi_app_ap_stop();
        else if (ap_command == ap_info) result = wifi_app_ap_info();
        else if (ap_command == ap_toggle) {
            result = wifi__is_ap_running() ? wifi_app_ap_stop() : wifi_app_ap_start();
        } else {
            ap_print_help(ap);
            result = -1;
        }
    }

    ap_free(root);
    return result;
}
