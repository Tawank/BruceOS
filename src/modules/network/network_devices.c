#include "network_devices.h"

#include <stdio.h>
#include <stdlib.h>

#include "core_sdk/dialog.h"
#include "core_sdk/net.h"
#include "core_sdk/netif.h"

#define NETWORK_DEVICES_MAX 256
#define NETWORK_DEVICES_LABEL_MAX (BRUCE_NET_IPV4_TEXT_MAX + 2 + BRUCE_NETIF_HOSTNAME_MAX)

typedef struct {
    netif__discovery_t scan;
    size_t count;
    netif__neighbor_t neighbors[NETWORK_DEVICES_MAX];
    netif__neighbor_details_t *details;
    char (*labels)[NETWORK_DEVICES_LABEL_MAX];
    bruce_dialog_choice_t choices[NETWORK_DEVICES_MAX + 2];
} network_devices__screen_t;

static bruce_result_t network_devices__interface(int *id, char *name, size_t capacity) {
    netif__info_t interfaces[BRUCE_NETIF_MAX];
    bruce_dialog_choice_t choices[BRUCE_NETIF_MAX];
    size_t indices[BRUCE_NETIF_MAX];
    size_t count = 0;
    int total = netif__list(interfaces, BRUCE_NETIF_MAX);
    for (int i = 0; i < total; ++i) {
        const netif__info_t *info = &interfaces[i];
        if (!info->up || (info->kind != BRUCE_NETIF_WIFI_STATION && info->kind != BRUCE_NETIF_WIFI_AP &&
                          info->kind != BRUCE_NETIF_ETHERNET && info->kind != BRUCE_NETIF_USB_ETHERNET))
            continue;
        indices[count] = i;
        choices[count++] = (bruce_dialog_choice_t){.label = info->name};
    }
    if (count == 0) {
        dialog__message(BRUCE_DIALOG_INFO, "Network devices", "Connect to Wi-Fi or Ethernet first.");
        return BRUCE_ERR_CANCELLED;
    }
    size_t selected = 0;
    if (count > 1) {
        bruce_result_t result = dialog__choice_ex(
            "Local network", "Choose a connection", choices, count, &selected, BRUCE_DIALOG_WINDOW
        );
        if (result != BRUCE_OK) return result;
    }
    const netif__info_t *info = &interfaces[indices[selected]];
    *id = info->id;
    snprintf(name, capacity, "%s", info->name);
    return BRUCE_OK;
}

static bruce_result_t network_devices__poll(void *context, bool *complete) {
    network_devices__screen_t *screen = context;
    netif__neighbor_t batch[BRUCE_NETIF_DISCOVERY_BATCH];
    int count = netif__discover_poll(&screen->scan, batch, complete);
    if (count < 0) return count;
    for (int i = 0; i < count && screen->count < NETWORK_DEVICES_MAX; ++i)
        screen->neighbors[screen->count++] = batch[i];
    return BRUCE_OK;
}

static bruce_result_t network_devices__scan(int id, network_devices__screen_t *screen) {
    bruce_result_t result = netif__discover_start(id, &screen->scan);
    if (result != BRUCE_OK) return result;
    screen->count = 0;
    bool complete = false;
    size_t selected = 0;
    const bruce_dialog_choice_t back = {.label = "Back"};
    const bruce_dialog_options_t options = {
        .style = BRUCE_DIALOG_STYLE_WINDOW,
        .poll = network_devices__poll,
        .poll_context = screen,
        .poll_interval_ms = 150,
        .out_poll_complete = &complete,
    };
    result = dialog__choice_ex("Finding devices", NULL, &back, 1, &selected, &options);
    return result == BRUCE_OK && !complete ? BRUCE_ERR_CANCELLED : result;
}

static const char *network_devices__type_label(netif__device_type_t type) {
    switch (type) {
        case BRUCE_NETIF_DEVICE_PRINTER: return "Printer";
        case BRUCE_NETIF_DEVICE_SCANNER: return "Scanner";
        case BRUCE_NETIF_DEVICE_MEDIA_PLAYER: return "Media player";
        case BRUCE_NETIF_DEVICE_FILE_SERVER: return "File server";
        default: return NULL;
    }
}

static bruce_result_t network_devices__open(char *host, size_t capacity) {
    int id;
    char name[BRUCE_NETIF_NAME_MAX];
    bruce_result_t result = network_devices__interface(&id, name, sizeof(name));
    if (result != BRUCE_OK) return result;
    network_devices__screen_t *screen = calloc(1, sizeof(*screen));
    if (screen == NULL) return BRUCE_ERR_NO_MEMORY;

    bool refresh = true;
    for (;;) {
        if (refresh) {
            result = network_devices__scan(id, screen);
            if (result != BRUCE_OK) {
                if (result != BRUCE_ERR_CANCELLED)
                    dialog__message(BRUCE_DIALOG_ERROR, "Network devices", result__to_string(result));
                break;
            }
            free(screen->details);
            free(screen->labels);
            screen->details = NULL;
            screen->labels = NULL;
            if (screen->count != 0) {
                screen->details = calloc(screen->count, sizeof(*screen->details));
                screen->labels = calloc(screen->count, sizeof(*screen->labels));
                if (screen->details == NULL || screen->labels == NULL) {
                    result = BRUCE_ERR_NO_MEMORY;
                    break;
                }
                (void)netif__describe_neighbors(id, screen->neighbors, screen->count, screen->details);
            }
            for (size_t i = 0; i < screen->count; ++i) {
                char address[BRUCE_NET_IPV4_TEXT_MAX];
                net__format_ipv4(screen->neighbors[i].ip, address, sizeof(address));
                const netif__neighbor_details_t *details = &screen->details[i];
                const char *hostname = details->hostname;
                const char *type = network_devices__type_label(details->type);
                const char *vendor = netif__mac_vendor(screen->neighbors[i].mac);
                const char *suffix = hostname[0] ? hostname : vendor != NULL ? vendor : type;
                snprintf(screen->labels[i], sizeof(screen->labels[i]), "%s%s%s",
                         address, suffix ? "  " : "", suffix ? suffix : "");
                screen->choices[i] = (bruce_dialog_choice_t){
                    .label = screen->labels[i], .right_text = suffix != type ? type : NULL,
                };
            }
            screen->choices[screen->count] = (bruce_dialog_choice_t){.label = "Rescan"};
            screen->choices[screen->count + 1] = (bruce_dialog_choice_t){.label = "Back"};
        }

        char summary[32];
        snprintf(summary, sizeof(summary), "%s: %u found", name, (unsigned)screen->count);
        size_t selected = 0;
        result = dialog__choice_ex(
            host ? "Choose a device" : "Network devices", summary, screen->choices,
            screen->count + 2, &selected, BRUCE_DIALOG_WINDOW
        );
        if (result != BRUCE_OK) break;
        refresh = selected == screen->count;
        if (refresh) continue;
        if (selected == screen->count + 1) {
            result = BRUCE_ERR_CANCELLED;
            break;
        }
        if (host != NULL) {
            net__format_ipv4(screen->neighbors[selected].ip, host, capacity);
            break;
        }

        const uint8_t *mac = screen->neighbors[selected].mac;
        char address[BRUCE_NET_IPV4_TEXT_MAX];
        net__format_ipv4(screen->neighbors[selected].ip, address, sizeof(address));
        const netif__neighbor_details_t *details = &screen->details[selected];
        const char *type = network_devices__type_label(details->type);
        const char *vendor = netif__mac_vendor(mac);
        char detail[144];
        snprintf(detail, sizeof(detail), "%s%s%s%s%s%s%s  %02X:%02X:%02X:%02X:%02X:%02X",
                 details->hostname, details->hostname[0] ? "\n" : "",
                 type ? type : "", type ? "\n" : "", vendor ? vendor : "", vendor ? "\n" : "",
                 name, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        dialog__message(BRUCE_DIALOG_INFO, address, detail);
    }
    free(screen->details);
    free(screen->labels);
    free(screen);
    return result;
}

bruce_result_t network_devices__pick(char *host, size_t capacity) {
    if (host == NULL || capacity < BRUCE_NET_IPV4_TEXT_MAX) return BRUCE_ERR_INVALID_ARGUMENT;
    return network_devices__open(host, capacity);
}

bruce_result_t network_devices__show(void) {
    bruce_result_t result = network_devices__open(NULL, 0);
    return result == BRUCE_ERR_CANCELLED ? BRUCE_OK : result;
}
