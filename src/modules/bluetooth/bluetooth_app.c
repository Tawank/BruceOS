#include "bluetooth_app.h"

#include "bluetooth_beacon.h"
#include "bluetooth_explorer.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "args.h"
#include "core_sdk/bluetooth.h"
#include "core_sdk/app_config.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/input.h"
#include "core_sdk/memory.h"
#include "core_sdk/process.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"

#define BLUETOOTH_APP__MAX_RESULTS 32
/* Scan window passed to bluetooth__scan_start()/bluetooth__scan_ble(). */
#define BLUETOOTH_APP__SCAN_MS 5000u
#define BLUETOOTH_APP__SCAN_POLL_INTERVAL_MS 100u

static bruce_result_t
bluetooth_app__message(bruce_dialog_kind_t type, const char *title, const char *message) {
    bruce_result_t result;
    do {
        result = dialog__message(type, title, message);
    } while (result == BRUCE_ERR_CANCELLED && display__await_redraw());
    return result;
}

static void bluetooth_app__print_address(const uint8_t *address) {
    stdio__printf(
        "%02X:%02X:%02X:%02X:%02X:%02X",
        address[0],
        address[1],
        address[2],
        address[3],
        address[4],
        address[5]
    );
}

static int bluetooth_app__scan_terminal(bool saved) {
    bluetooth__device_t devices[BLUETOOTH_APP__MAX_RESULTS];
    int count = saved ? bluetooth__bonded_devices(devices, BLUETOOTH_APP__MAX_RESULTS) :
                        bluetooth__scan_ble(devices, BLUETOOTH_APP__MAX_RESULTS, BLUETOOTH_APP__SCAN_MS);
    if (count < 0) {
        stdio__printf("BLE scan failed: %d\n", count);
        return count;
    }
    for (int i = 0; i < count; ++i) {
        bluetooth_app__print_address(devices[i].address);
        if (saved) {
            stdio__printf(" %s\n", devices[i].address_type ? "random" : "public");
            continue;
        }
        stdio__printf(
            " %s rssi=%d name=%s\n", devices[i].address_type ? "random" : "public", devices[i].rssi,
            devices[i].name[0] != '\0' ? devices[i].name : "(unnamed)"
        );
    }
    return 0;
}

typedef struct {
    bluetooth__device_t *devices;
    size_t capacity;
    int result;
    bool active;
} bluetooth_app_gui_scan_t;

static bruce_result_t bluetooth_app__poll_scan(void *context, bool *out_complete) {
    bluetooth_app_gui_scan_t *scan = context;
    scan->result = bluetooth__scan_poll(scan->devices, scan->capacity, 0);
    if (scan->result == BRUCE_ERR_TIMEOUT) { return BRUCE_OK; }
    scan->active = false;
    *out_complete = true;
    return BRUCE_OK;
}

static void bluetooth_app__cancel_scan(void *context) {
    bluetooth_app_gui_scan_t *scan = context;
    if (!scan->active) return;
    /* A polling dialog__choice_ex() reports a foreground handoff as a
     * cancellation too. Keep the radio scan alive in that case so the same
     * picker can resume once this process is foreground again. */
    bruce_process_snapshot_t snapshot;
    bruce_process_id_t self = process__current_id();
    if (self != BRUCE_PROCESS_ID_INVALID && process__snapshot(self, &snapshot) == BRUCE_OK &&
        snapshot.state == BRUCE_PROCESS_BACKGROUND) {
        return;
    }
    (void)bluetooth__scan_cancel();
}

/* Presents the scan as a live choice dialog instead of blocking on one long
 * scan wait -- same shape as wifi_app__gui_scan() (wifi_app.c). Back leaves
 * through dialog cleanup, which aborts only a scan that has not already
 * completed. */
static int bluetooth_app__gui_scan(bluetooth__device_t *devices, size_t capacity) {
    bruce_result_t start = bluetooth__scan_start(BLUETOOTH_APP__SCAN_MS);
    if (start != BRUCE_OK) return (int)start;
    bluetooth_app_gui_scan_t scan = {
        .devices = devices, .capacity = capacity, .result = BRUCE_ERR_TIMEOUT, .active = true
    };
    const bruce_dialog_choice_t choices[] = {
        {.label = "Back", .value = "back"},
    };
    for (;;) {
        size_t selected = 0;
        bool complete = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = bluetooth_app__poll_scan,
            .poll_context = &scan,
            .poll_interval_ms = BLUETOOTH_APP__SCAN_POLL_INTERVAL_MS,
            .poll_cleanup = bluetooth_app__cancel_scan,
            .out_poll_complete = &complete,
        };
        bruce_result_t dialog_result = dialog__choice_ex(
            "BLE Scanning...", NULL, choices, sizeof(choices) / sizeof(choices[0]), &selected, &options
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

static const char *bluetooth_app__state(const bluetooth__link_t *link) {
    switch (link->state) {
        case BLUETOOTH_LINK_CONNECTING: return "Connecting";
        case BLUETOOTH_LINK_PAIRING: return "Pairing";
        case BLUETOOTH_LINK_DISCOVERING: return "Finding inputs";
        case BLUETOOTH_LINK_CLOSING: return "Disconnecting";
        case BLUETOOTH_LINK_READY:
            if (link->gamepad && link->mode == BLUETOOTH_LINK_KEYBOARD) return "Keyboard + gamepad";
            if (link->gamepad) return "Gamepad connected";
            if (link->mode == BLUETOOTH_LINK_KEYBOARD) return "Keyboard connected";
            if (link->mode == BLUETOOTH_LINK_PAIR) return "Encrypted connection";
            return "Connected";
        default: return "Disconnected";
    }
}

static bruce_result_t bluetooth_app__poll_link(void *context, bool *complete) {
    bluetooth__link_t *link = context;
    bruce_result_t result = bluetooth__link_status(link);
    if (result == BRUCE_OK)
        *complete = link->state == BLUETOOTH_LINK_READY || link->state == BLUETOOTH_LINK_IDLE;
    return result;
}

static bruce_result_t bluetooth_app__wait(bool gui, bool saved_only, bool remote) {
    bluetooth__link_t link = {0};
    bool complete = false;
    bruce_result_t result = BRUCE_OK;
    if (gui) {
        const bruce_dialog_choice_t cancel = {.label = "Cancel", .value = "cancel"};
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW, .poll = bluetooth_app__poll_link, .poll_context = &link,
            .poll_interval_ms = 100, .out_poll_complete = &complete,
        };
        size_t selected = 0;
        do {
            result = dialog__choice_ex(
                saved_only ? "Finding saved device" : "Connecting...", NULL, &cancel, 1, &selected, &options
            );
        } while (result == BRUCE_ERR_CANCELLED && display__await_redraw());
    } else {
        while ((result = bluetooth_app__poll_link(&link, &complete)) == BRUCE_OK && !complete) {
            result = runtime__delay(100);
            if (result != BRUCE_OK) break;
        }
    }
    if (!complete || result != BRUCE_OK) {
        (void)bluetooth__disconnect();
        return result == BRUCE_OK ? BRUCE_ERR_CANCELLED : result;
    }
    if (link.state == BLUETOOTH_LINK_IDLE)
        return link.result == BRUCE_OK ? BRUCE_ERR_CANCELLED : link.result;
    if (remote) return BRUCE_OK;
    if (gui) {
        const bruce_dialog_choice_t rows[] = {{.label = "Done"}, {.label = "Explore services"}};
        size_t selected = 0;
        if (dialog__choice(bluetooth_app__state(&link), NULL, rows, 2, &selected) == BRUCE_OK && selected == 1)
            (void)bluetooth_explorer__run(true, false, -1, false);
    }
    else stdio__printf("%s\n", bluetooth_app__state(&link));
    return BRUCE_OK;
}

static void bluetooth_app__details(const bluetooth__device_t *device, char *out, size_t size) {
    const uint8_t *a = device->address;
    char signal[20] = {0};
    if (device->rssi) snprintf(signal, sizeof(signal), "  %d dBm", device->rssi);
    snprintf(out, size, "%s%s%02X:%02X:%02X:%02X:%02X:%02X%s",
             device->name, device->name[0] ? "  " : "", a[0], a[1], a[2], a[3], a[4], a[5], signal);
}

static bool bluetooth_app__forget(const bluetooth__device_t *device) {
    char details[128];
    bluetooth_app__details(device, details, sizeof(details));
    const bruce_dialog_choice_t actions[] = {
        {.label = "Cancel", .value = "cancel"}, {.label = "Forget device", .value = "forget"},
    };
    size_t selected = 0;
    if (dialog__choice("Remove pairing?", details, actions, 2, &selected) != BRUCE_OK || selected != 1)
        return false;
    bruce_result_t result = bluetooth__forget(device);
    if (result != BRUCE_OK)
        (void)bluetooth_app__message(BRUCE_DIALOG_ERROR, "Cannot forget device", result__to_string(result));
    return result == BRUCE_OK;
}

static bool bluetooth_app__device(const bluetooth__device_t *device, bool saved, bool saved_only) {
    char details[128];
    bluetooth_app__details(device, details, sizeof(details));
    bluetooth__link_t link;
    if (bluetooth__link_status(&link) == BRUCE_ERR_UNSUPPORTED) {
        (void)bluetooth_app__message(BRUCE_DIALOG_INFO, "BLE Device", details);
        return false;
    }
    const bruce_dialog_choice_t actions[] = {
        {.label = "Connect", .value = "connect"},
        {.label = "Forget device", .value = "forget"},
        {.label = "Back", .value = "back"},
    };
    const bruce_dialog_choice_t *choices = saved ? actions : (const bruce_dialog_choice_t[]){
        actions[0], actions[2],
    };
    size_t selected = 0;
    bruce_result_t result;
    do {
        result = dialog__choice_ex(
            saved_only ? "Not seen in scan" : "BLE Device", details, choices, saved ? 3 : 2, &selected,
            BRUCE_DIALOG_WINDOW
        );
    } while (result == BRUCE_ERR_CANCELLED && display__await_redraw());
    if (result != BRUCE_OK) return false;
    if (saved && selected == 1) return bluetooth_app__forget(device);
    if (selected != 0) return false;
    result = bluetooth__connect(device, BLUETOOTH_LINK_CONNECT);
    if (result == BRUCE_OK) result = bluetooth_app__wait(true, saved_only, false);
    if (saved_only && result == BRUCE_ERR_NOT_FOUND)
        (void)bluetooth_app__message(BRUCE_DIALOG_INFO, "Device not found", "Check advertising and rescan");
    else if (result != BRUCE_OK && result != BRUCE_ERR_CANCELLED)
        (void)bluetooth_app__message(BRUCE_DIALOG_ERROR, "Connection failed", result__to_string(result));
    return result == BRUCE_OK;
}

/* A connected peripheral can stop advertising, so expose it before scanning. */
static bool bluetooth_app__manage(void) {
    bluetooth__link_t link;
    if (bluetooth__link_status(&link) != BRUCE_OK || link.state == BLUETOOTH_LINK_IDLE) return true;
    char details[128];
    bluetooth_app__details(&link.device, details, sizeof(details));
    bruce_dialog_choice_t actions[5];
    size_t count = 0;
    actions[count++] = (bruce_dialog_choice_t){.label = "Disconnect", .value = "disconnect"};
    if (link.bonded) actions[count++] = (bruce_dialog_choice_t){.label = "Forget device", .value = "forget"};
    if (link.state == BLUETOOTH_LINK_READY)
        actions[count++] = (bruce_dialog_choice_t){.label = "Explore services", .value = "explore"};
    actions[count++] = (bruce_dialog_choice_t){.label = "Continue scanning", .value = "scan"};
    actions[count++] = (bruce_dialog_choice_t){.label = "Back", .value = "back"};
    size_t selected = 0;
    bruce_result_t result;
    do {
        result = dialog__choice_ex(bluetooth_app__state(&link), details, actions, count, &selected, BRUCE_DIALOG_WINDOW);
    } while (result == BRUCE_ERR_CANCELLED && display__await_redraw());
    if (result != BRUCE_OK || selected == count - 1) return false;
    if (!strcmp(actions[selected].value, "explore")) {
        (void)bluetooth_explorer__run(true, false, -1, false);
        return false;
    }
    if (link.bonded && selected == 1) return bluetooth_app__forget(&link.device);
    if (selected == 0) (void)bluetooth__disconnect();
    return true;
}

/* devices/labels/choices are heap-allocated (rather than kept as ~6 KB of
 * combined locals) so this fits comfortably in the app's small process
 * stack; see memory__malloc()'s process-scoped allocator in core_sdk/memory.h. */
static int bluetooth_app__scan_gui(void) {
    if (!bluetooth_app__manage()) return BRUCE_OK;
    bluetooth__device_t *devices = memory__calloc(BLUETOOTH_APP__MAX_RESULTS * 2, sizeof(*devices));
    if (devices == NULL) return BRUCE_ERR_NO_MEMORY;

    for (;;) {
        int count = bluetooth_app__gui_scan(devices, BLUETOOTH_APP__MAX_RESULTS);
        if (count == BRUCE_ERR_CANCELLED) break;
        if (count < 0) {
            char message[48];
            snprintf(message, sizeof(message), "BLE scan failed: %s", result__to_string(count));
            (void)bluetooth_app__message(BRUCE_DIALOG_ERROR, "Bluetooth", message);
            memory__free(devices);
            return count;
        }
        /* Saved peers may be offline or may have stopped advertising. */
        bool saved[BLUETOOTH_APP__MAX_RESULTS * 2] = {0};
        int scanned = count;
        bluetooth__device_t *bonds = devices + scanned;
        int bonded = bluetooth__bonded_devices(bonds, BLUETOOTH_APP__MAX_RESULTS);
        for (int i = 0; i < bonded; ++i) {
            int index = 0;
            while (index < count && (devices[index].address_type != bonds[i].address_type ||
                   memcmp(devices[index].address, bonds[i].address, BRUCE_BLUETOOTH_ADDRESS_LEN))) ++index;
            if (index == count) devices[count++] = bonds[i];
            saved[index] = true;
        }
        if (count == 0) {
            const bruce_dialog_choice_t choices[] = {
                {.label = "Rescan", .value = "rescan", .icon_name = "bluetooth"},
                {.label = "Back", .value = "back"},
            };
            size_t selected = 0;
            bruce_result_t choice_result;
            do {
                choice_result = dialog__choice_ex(
                    "BLE Scan",
                    "No advertisements found",
                    choices,
                    sizeof(choices) / sizeof(choices[0]),
                    &selected,
                    BRUCE_DIALOG_WINDOW
                );
            } while (choice_result == BRUCE_ERR_CANCELLED && display__await_redraw());
            if (choice_result == BRUCE_OK && selected == 0) continue;
            break;
        }

        char (*labels)[96] = memory__calloc((size_t)count, sizeof(*labels));
        bruce_dialog_choice_t *choices = memory__calloc((size_t)count + 2u, sizeof(*choices));
        if (labels == NULL || choices == NULL) {
            memory__free(labels);
            memory__free(choices);
            memory__free(devices);
            return BRUCE_ERR_NO_MEMORY;
        }
        for (int i = 0; i < count; ++i) {
            snprintf(
                labels[i],
                sizeof(labels[i]),
                "%s  %d dBm",
                devices[i].name[0] != '\0' ? devices[i].name : "(unnamed)",
                devices[i].rssi
            );
            if (i >= scanned) {
                const uint8_t *a = devices[i].address;
                snprintf(labels[i], sizeof(labels[i]), "%02X:%02X:%02X:%02X:%02X:%02X",
                         a[0], a[1], a[2], a[3], a[4], a[5]);
            }
            if (saved[i]) choices[i].right_text = i < scanned ? "Paired" : "Saved";
            choices[i].label = labels[i];
            choices[i].value = labels[i];
            choices[i].icon_name = "bluetooth";
        }
        choices[count] = (bruce_dialog_choice_t){.label = "Rescan", .value = "rescan"};
        choices[count + 1] = (bruce_dialog_choice_t){.label = "Back", .value = "back"};

        bool rescan = false;
        for (;;) {
            size_t selected = 0;
            bruce_result_t choice_result;
            do {
                choice_result = dialog__choice_ex(
                    "BLE Devices", NULL, choices, (size_t)count + 2u, &selected,
                    BRUCE_DIALOG_WINDOW
                );
            } while (choice_result == BRUCE_ERR_CANCELLED && display__await_redraw());
            if (choice_result != BRUCE_OK || selected == (size_t)count + 1u) break;
            if (selected == (size_t)count) {
                rescan = true;
                break;
            }
            if (bluetooth_app__device(&devices[selected], saved[selected], selected >= (size_t)scanned)) break;
        }
        memory__free(labels);
        memory__free(choices);
        if (!rescan) break;
    }
    memory__free(devices);
    return 0;
}

static int bluetooth_app__peer(ArgParser *command, bluetooth__link_mode_t mode, bool forget) {
    bluetooth__device_t device = {0};
    const char *type = ap_get_arg(command, "type");
    if (type && !strcmp(type, "random")) device.address_type = 1;
    else if (type && strcmp(type, "public")) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t result = bluetooth__parse_address(ap_get_arg(command, "address"), device.address);
    if (result == BRUCE_OK && forget) return bluetooth__forget(&device);
    if (result == BRUCE_OK) result = bluetooth__connect(&device, mode);
    if (result == BRUCE_OK) result = bluetooth_app__wait(false, false, false);
    if (result != BRUCE_OK) stdio__printf("BLE connection failed: %s\n", result__to_string(result));
    return result;
}

static int bluetooth_app__remote(void) {
    bluetooth__link_t link;
    bruce_result_t result = bluetooth__link_status(&link);
    if (result != BRUCE_OK) return result;
    if (link.state == BLUETOOTH_LINK_IDLE) {
        char saved[24];
        bluetooth__device_t device = {0};
        if (!app_config__get_string("bluetooth", "last_desk", "", saved, sizeof(saved)) ||
            (saved[0] != '0' && saved[0] != '1') || saved[1] != '/' ||
            bluetooth__parse_address(saved + 2, device.address) != BRUCE_OK)
            return bluetooth_app__scan_gui();
        device.address_type = saved[0] - '0';
        const bruce_dialog_choice_t rows[] = {
            {.label = "Reconnect IDASEN"}, {.label = "BLE scan"}, {.label = "Back"},
        };
        size_t selected = 0;
        result = dialog__choice("BLE Remote", saved + 2, rows, 3, &selected);
        if (result != BRUCE_OK || selected == 2) return result;
        if (selected == 1) return bluetooth_app__scan_gui();
        result = bluetooth__connect(&device, BLUETOOTH_LINK_CONNECT);
        if (result == BRUCE_OK) result = bluetooth_app__wait(true, true, true);
        if (result != BRUCE_OK) {
            if (result != BRUCE_ERR_CANCELLED)
                (void)bluetooth_app__message(BRUCE_DIALOG_ERROR, "Reconnect failed", result__to_string(result));
            return result;
        }
    }
    return bluetooth_explorer__run(true, true, -1, false);
}

int bluetooth_app_main(int argc, char **argv) {
    ArgParser *root = ap_new_parser();
    if (root == NULL) return BRUCE_ERR_NO_MEMORY;
    ap_set_helptext(root, "Scan, connect and pair Bluetooth LE devices.");
    ArgParser *scan = ap_new_cmd(root, "scan");
    ArgParser *links[] = {ap_new_cmd(root, "connect"), ap_new_cmd(root, "pair"), ap_new_cmd(root, "keyboard"),
                          ap_new_cmd(root, "forget")};
    ArgParser *bonded = ap_new_cmd(root, "bonded");
    ArgParser *status_cmd = ap_new_cmd(root, "status");
    ArgParser *disconnect = ap_new_cmd(root, "disconnect");
    ArgParser *explore = ap_new_cmd(root, "explore");
    ArgParser *monitor = ap_new_cmd(root, "monitor");
    ArgParser *desk = ap_new_cmd(root, "desk");
    ArgParser *remote = ap_new_cmd(root, "remote");
    ArgParser *beacon = ap_new_cmd(root, "beacon");
    if (!beacon || !desk || !explore || !monitor || !remote || !scan || !links[0] || !links[1] || !links[2] || !links[3] || !bonded || !status_cmd || !disconnect) {
        ap_free(root);
        return BRUCE_ERR_NO_MEMORY;
    }
    ap_add_optional_arg(explore, "index", "Read a characteristic by index");
    ap_add_required_arg(monitor, "index", "Watch a characteristic by index");
    ap_set_helptext(explore, "List BLE services or read a characteristic.");
    ap_set_helptext(monitor, "Stream characteristic updates until cancelled.");
    ap_add_required_arg(desk, "action", "height, up, down or stop");
    ap_set_helptext(desk, "Read IDASEN height or request a short movement.");
    ap_set_helptext(remote, "Show saved BLE readouts.");
    ap_set_helptext(
        beacon,
        "Broadcast fake BLE pairing pop-ups until stopped. Type: all (default), apple, apple-action, "
        "apple-lost, windows, android, samsung, speakers, ibeacon, or custom <name...>. Options: --tx "
        "low|medium|high|max, --interval <ms>, --mac-every <n> (0 = fixed address)."
    );
    ap_allow_extra_args(beacon);
    ap_unknown_options_as_args(beacon);
    ap_add_str_opt(beacon, "tx", "");       /* low | medium | high | max (default) */
    ap_add_int_opt(beacon, "interval", 0);  /* ms between devices (default 100) */
    ap_add_int_opt(beacon, "mac-every", 1); /* new random address every N (0 = fixed) */
    ap_set_helptext(scan, "List nearby BLE advertisements.");
    ap_set_helptext(links[0], "Connect and enable compatible keyboards and gamepads automatically.");
    ap_set_helptext(links[1], "Connect and request pairing.");
    ap_set_helptext(links[2], "Pair and use a Bruce Keyboard for input.");
    ap_set_helptext(links[3], "Remove a saved BLE pairing.");
    ap_set_helptext(bonded, "List saved BLE pairings.");
    ap_set_helptext(status_cmd, "Show the current BLE connection.");
    ap_set_helptext(disconnect, "Close the BLE connection or cancel pairing.");
    for (size_t i = 0; i < 4; i++) {
        ap_add_required_arg(links[i], "address", "BLE address from scan");
        ap_add_optional_arg(links[i], "type", "public (default) or random");
    }
    if (!ap_parse(root, argc, argv)) {
        ap_status_t status = ap_get_status(root);
        if (status != AP_STATUS_HELP && status != AP_STATUS_VERSION)
            ap_print_help(ap_get_cmd_parser(root) != NULL ? ap_get_cmd_parser(root) : root);
        int result = status == AP_STATUS_HELP || status == AP_STATUS_VERSION ? BRUCE_OK
                     : status == AP_STATUS_NO_MEMORY                         ? BRUCE_ERR_NO_MEMORY
                                                                             : BRUCE_ERR_INVALID_ARGUMENT;
        ap_free(root);
        return result;
    }

    ArgParser *command = ap_get_cmd_parser(root);
    int result;
    if (command == beacon) result = bluetooth_beacon__run(beacon);
    else if (command == remote && runtime__is_gui_requested()) result = bluetooth_app__remote();
    else if (command == desk) result = bluetooth_explorer__desk(ap_get_arg(command, "action"));
    else if (command == explore || command == monitor || command == remote) {
        const char *arg = command == remote ? NULL : ap_get_arg(command, "index");
        char *end = NULL;
        long index = arg ? strtol(arg, &end, 10) : -1;
        if (arg && (!*arg || *end || index < 0 || index > 255)) result = BRUCE_ERR_INVALID_ARGUMENT;
        else result = bluetooth_explorer__run(!arg && runtime__is_gui_requested(), command == remote,
                                               index, command == monitor);
    } else if (command == disconnect) result = bluetooth__disconnect();
    else if (command == bonded) result = bluetooth_app__scan_terminal(true);
    else if (command == status_cmd) {
        bluetooth__link_t link;
        result = bluetooth__link_status(&link);
        if (result == BRUCE_OK) {
            if (link.state != BLUETOOTH_LINK_IDLE) bluetooth_app__print_address(link.device.address);
            stdio__printf(" %s\n", bluetooth_app__state(&link));
        }
    } else if (command == links[0] || command == links[1] || command == links[2] || command == links[3]) {
        result = bluetooth_app__peer(command, command == links[2] ? BLUETOOTH_LINK_KEYBOARD :
                                       command == links[1] ? BLUETOOTH_LINK_PAIR : BLUETOOTH_LINK_CONNECT,
                                       command == links[3]);
    } else result = runtime__is_gui_requested() ? bluetooth_app__scan_gui() : bluetooth_app__scan_terminal(false);
    ap_free(root);
    return result;
}
