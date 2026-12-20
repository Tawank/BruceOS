#include "network_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "core_sdk/dialog.h"
#include "core_sdk/net.h"
#include "core_sdk/usb.h"
#include "core_sdk/wifi.h"

static const char *network_app__kind_icon(bruce_netif_kind_t kind) {
    switch (kind) {
        case BRUCE_NETIF_WIFI_STATION: return "wifi";
        case BRUCE_NETIF_WIFI_AP: return "access-point";
        case BRUCE_NETIF_USB_ETHERNET:
        case BRUCE_NETIF_ETHERNET: return "ethernet";
        case BRUCE_NETIF_CELLULAR: return "signal-cellular-3";
        case BRUCE_NETIF_OTHER: break;
    }
    return "lan";
}

/* Closes a screen when what it shows changed, so it is drawn again. */
typedef struct {
    netif__info_t shown[BRUCE_NETIF_MAX];
    int count;
    int choice;
    bool bridge;
    int link_id;
    unsigned link_speed;
    bool full_duplex;
} network_app__snapshot_t;

static void network_app__snapshot(network_app__snapshot_t *snapshot, int link_id) {
    memset(snapshot, 0, sizeof(*snapshot));
    snapshot->count = netif__list(snapshot->shown, BRUCE_NETIF_MAX);
    snapshot->choice = netif__uplink_choice();
    snapshot->bridge = netif__bridge_enabled();
    snapshot->link_id = link_id;
    if (link_id >= 0)
        netif__ethernet_link(link_id, &snapshot->link_speed, &snapshot->full_duplex);
}

/* Field by field: the structs' padding is not cleared. */
static bool network_app__same(const netif__info_t *a, const netif__info_t *b) {
    return a->id == b->id && a->kind == b->kind && strcmp(a->name, b->name) == 0 &&
           memcmp(a->mac, b->mac, sizeof(a->mac)) == 0 && a->up == b->up && a->uplink == b->uplink &&
           a->dhcp_client == b->dhcp_client && a->dhcp_server == b->dhcp_server && a->nat == b->nat &&
           a->ip == b->ip && a->netmask == b->netmask && a->gateway == b->gateway && a->dns == b->dns;
}

static bruce_result_t network_app__changed_poll(void *context, bool *out_complete) {
    const network_app__snapshot_t *shown = context;
    network_app__snapshot_t *now = malloc(sizeof(*now));
    if (now == NULL) return BRUCE_OK;
    network_app__snapshot(now, shown->link_id);
    bool changed = now->count != shown->count || now->choice != shown->choice ||
                   now->bridge != shown->bridge || now->link_speed != shown->link_speed ||
                   now->full_duplex != shown->full_duplex;
    for (int i = 0; !changed && i < now->count; ++i)
        changed = !network_app__same(&now->shown[i], &shown->shown[i]);
    *out_complete = changed;
    free(now);
    return BRUCE_OK;
}

static bruce_result_t network_app__choose(
    const char *title, const char *message, const bruce_dialog_choice_t *choices, size_t count,
    size_t *selected, network_app__snapshot_t *snapshot, bool *out_changed
) {
    *out_changed = false;
    const bruce_dialog_options_t options = {
        .style = BRUCE_DIALOG_STYLE_WINDOW,
        .poll = network_app__changed_poll,
        .poll_context = snapshot,
        .poll_interval_ms = NETWORK_APP__REFRESH_MS,
        .out_poll_complete = out_changed,
    };
    if (*selected >= count) *selected = 0;
    return dialog__choice_ex(title, message, choices, count, selected, &options);
}

static void network_app__show_error(const char *title, bruce_result_t result, const char *why) {
    if (result != BRUCE_OK && result != BRUCE_ERR_CANCELLED)
        dialog__message(BRUCE_DIALOG_ERROR, title, why != NULL ? why : network_app__error(result));
}

typedef enum {
    NETWORK_APP__ROW_INFO,
    NETWORK_APP__ROW_UPLINK,
    NETWORK_APP__ROW_AUTO,
    NETWORK_APP__ROW_ADDRESS,
    NETWORK_APP__ROW_SHARE,
    NETWORK_APP__ROW_BACK,
} network_app__row_t;

typedef struct {
    network_app__snapshot_t snapshot;
    netif__info_t info;
    char state[16], address[24], gateway[BRUCE_NET_IPV4_TEXT_MAX], dns[BRUCE_NET_IPV4_TEXT_MAX], mac[18];
    char ssid[33], link[32];
    char address_label[24], share_label[24], message[48];
    bruce_dialog_choice_t choices[12];
    network_app__row_t rows[12];
} network_app__interface_screen_t;

/* One interface: what it has, and what can be done with it. */
int network_app__interface_gui(int id) {
    network_app__interface_screen_t *screen = calloc(1, sizeof(*screen));
    if (screen == NULL) return BRUCE_ERR_NO_MEMORY;
    size_t selected = 0;
    int exit_result = BRUCE_OK;
    for (;;) {
        network_app__snapshot(&screen->snapshot, id);
        netif__info_t *info = &screen->info;
        if (netif__get(id, info) != BRUCE_OK) break; /* Gone: Wi-Fi turned off, adapter unplugged. */
        const char *title = network_app__kind_label(info->kind);
        bool ap = info->kind == BRUCE_NETIF_WIFI_AP, cellular = info->kind == BRUCE_NETIF_CELLULAR;
        bool bridged = screen->snapshot.bridge && network_app__wired(info->kind);
        snprintf(screen->state, sizeof(screen->state), "%s", bridged ? "Bridged" : network_app__state(info));
        network_app__format_address(info, screen->address, sizeof(screen->address));
        network_app__format_ip(info->gateway, screen->gateway, sizeof(screen->gateway));
        network_app__format_ip(info->dns, screen->dns, sizeof(screen->dns));
        network_app__format_mac(info->mac, screen->mac, sizeof(screen->mac));
        snprintf(
            screen->message,
            sizeof(screen->message),
            "%s, %s",
            info->name,
            bridged                    ? "bridge port"
            : cellular                 ? "from the network"
            : ap || !info->dhcp_client ? "fixed address"
                                       : "DHCP"
        );

        size_t count = 0;
        bruce_dialog_choice_t *choices = screen->choices;
        network_app__row_t *rows = screen->rows;
#define NETWORK_APP__ROW(row, ...)                                                                           \
    do {                                                                                                     \
        rows[count] = (row);                                                                                 \
        choices[count++] = (bruce_dialog_choice_t){__VA_ARGS__};                                             \
    } while (0)
        NETWORK_APP__ROW(NETWORK_APP__ROW_INFO, .label = "Status", .right_text = screen->state);
        if (screen->snapshot.link_speed != 0) {
            snprintf(
                screen->link, sizeof(screen->link), "%u Mbps, %s duplex",
                screen->snapshot.link_speed, screen->snapshot.full_duplex ? "full" : "half"
            );
            NETWORK_APP__ROW(NETWORK_APP__ROW_INFO, .label = "Link", .right_text = screen->link);
        }
        const char *ssid = ap ? wifi__get_ap_ssid()
                              : info->kind == BRUCE_NETIF_WIFI_STATION && wifi__is_connected()
                                    ? wifi__get_ssid() : NULL;
        if (ssid != NULL) {
            snprintf(screen->ssid, sizeof(screen->ssid), "%s", ssid);
            NETWORK_APP__ROW(NETWORK_APP__ROW_INFO, .label = "SSID", .right_text = screen->ssid);
        }
        NETWORK_APP__ROW(NETWORK_APP__ROW_INFO, .label = "Address", .right_text = screen->address);
        if (!ap) NETWORK_APP__ROW(NETWORK_APP__ROW_INFO, .label = "Gateway", .right_text = screen->gateway);
        if (!ap) NETWORK_APP__ROW(NETWORK_APP__ROW_INFO, .label = "DNS", .right_text = screen->dns);
        if (!cellular) NETWORK_APP__ROW(NETWORK_APP__ROW_INFO, .label = "MAC", .right_text = screen->mac);
        int choice = screen->snapshot.choice;
        if (choice == id && !bridged) {
            NETWORK_APP__ROW(NETWORK_APP__ROW_AUTO, .label = "Stop preferring it for internet");
        } else if (!bridged && !ap && !info->nat && !info->dhcp_server) {
            NETWORK_APP__ROW(NETWORK_APP__ROW_UPLINK, .label = "Prefer it for internet");
        }
        if (!cellular && !bridged) {
            snprintf(screen->address_label, sizeof(screen->address_label), "Set address");
            NETWORK_APP__ROW(NETWORK_APP__ROW_ADDRESS, .label = screen->address_label);
            if (!info->uplink || info->nat) {
                snprintf(
                    screen->share_label,
                    sizeof(screen->share_label),
                    "Share internet: %s",
                    info->nat ? "ON" : "OFF"
                );
                NETWORK_APP__ROW(NETWORK_APP__ROW_SHARE, .label = screen->share_label);
            }
        }
        NETWORK_APP__ROW(NETWORK_APP__ROW_BACK, .label = "Back");
#undef NETWORK_APP__ROW

        bool changed = false;
        bruce_result_t result = network_app__choose(
            title, screen->message, choices, count, &selected, &screen->snapshot, &changed
        );
        if (result == BRUCE_ERR_CANCELLED) break;
        if (result != BRUCE_OK) {
            exit_result = result;
            break;
        }
        if (changed) continue;
        const char *why = NULL;
        switch (rows[selected]) {
            case NETWORK_APP__ROW_INFO: break;
            case NETWORK_APP__ROW_UPLINK: result = netif__set_uplink(id); break;
            case NETWORK_APP__ROW_AUTO: result = netif__set_uplink(-1); break;
            case NETWORK_APP__ROW_ADDRESS: result = network_app__address_gui(info); break;
            case NETWORK_APP__ROW_SHARE: result = network_app__share(info, !info->nat, &why); break;
            case NETWORK_APP__ROW_BACK: free(screen); return BRUCE_OK;
        }
        network_app__show_error(title, result, why);
    }
    free(screen);
    return exit_result;
}

/* No such interface yet: say how to get one. */
int network_app__missing_gui(const char *name) {
    if (strcasecmp(name, "ethernet") == 0 || strcasecmp(name, "eth") == 0) {
        if (!usb__mode_supported(BRUCE_USB_MODE_HOST)) {
            dialog__message(BRUCE_DIALOG_INFO, "Ethernet", "No Ethernet on this device");
            return BRUCE_OK;
        }
        if (usb__mode() == BRUCE_USB_MODE_HOST) {
            dialog__message(BRUCE_DIALOG_INFO, "Ethernet", "Plug in a USB Ethernet adapter");
            return BRUCE_OK;
        }
        const bruce_dialog_choice_t choices[] = {
            {.label = "Switch USB to Host", .value = "host"},
            {.label = "Back",               .value = "back"},
        };
        size_t selected = 0;
        bruce_result_t result = dialog__choice_ex(
            "Ethernet",
            "A USB Ethernet adapter needs USB in Host mode",
            choices,
            2,
            &selected,
            BRUCE_DIALOG_WINDOW
        );
        if (result == BRUCE_OK && selected == 0) {
            result = usb__set_mode(BRUCE_USB_MODE_HOST);
            if (result == BRUCE_ERR_BUSY)
                dialog__message(BRUCE_DIALOG_ERROR, "Ethernet", "Unplug the computer or charger first");
            else if (result == BRUCE_OK)
                dialog__message(BRUCE_DIALOG_INFO, "Ethernet", "Now plug in the adapter");
            else network_app__show_error("Ethernet", result, NULL);
        }
        return BRUCE_OK;
    }
    if (strcasecmp(name, "cellular") == 0 || strcasecmp(name, "ppp") == 0) return network_app__mobile_gui();
    if (strcasecmp(name, "wifi") == 0 || strcasecmp(name, "ap") == 0) {
        dialog__message(
            BRUCE_DIALOG_INFO,
            "Wi-Fi",
            strcasecmp(name, "ap") == 0 ? "Start the access point first" : "Turn Wi-Fi on first"
        );
        return BRUCE_OK;
    }
    dialog__message(BRUCE_DIALOG_ERROR, "Network", "No such connection");
    return BRUCE_ERR_NOT_FOUND;
}

static bruce_result_t network_app__uplink_gui(void) {
    netif__info_t list[BRUCE_NETIF_MAX];
    int count = netif__list(list, BRUCE_NETIF_MAX);
    bruce_dialog_choice_t choices[BRUCE_NETIF_MAX + 1];
    int ids[BRUCE_NETIF_MAX + 1];
    size_t shown = 0, selected = 0;
    int choice = netif__uplink_choice();
    ids[shown] = -1;
    choices[shown++] = (bruce_dialog_choice_t){.label = "Automatic", .right_text = "wired, Wi-Fi, mobile"};
    for (int i = 0; i < count; ++i) {
        if (list[i].kind == BRUCE_NETIF_WIFI_AP) continue;
        if (list[i].id == choice) selected = shown;
        ids[shown] = list[i].id;
        choices[shown++] = (bruce_dialog_choice_t){
            .label = network_app__kind_label(list[i].kind),
            .icon_name = network_app__kind_icon(list[i].kind),
            .right_text = list[i].name,
        };
    }
    bruce_result_t result =
        dialog__choice_ex("Internet over", NULL, choices, shown, &selected, BRUCE_DIALOG_WINDOW);
    if (result != BRUCE_OK) return BRUCE_OK;
    return netif__set_uplink(ids[selected]);
}

typedef struct {
    network_app__snapshot_t snapshot;
    char right[BRUCE_NETIF_MAX][24];
    char uplink_label[40], message[48];
    bruce_dialog_choice_t choices[BRUCE_NETIF_MAX + 4];
} network_app__list_screen_t;

/* Every interface, and which one carries the internet. */
int network_app__list_gui(void) {
    network_app__list_screen_t *screen = calloc(1, sizeof(*screen));
    if (screen == NULL) return BRUCE_ERR_NO_MEMORY;
    size_t selected = 0;
    int exit_result = BRUCE_OK;
    for (;;) {
        network_app__snapshot(&screen->snapshot, -1);
        const netif__info_t *list = screen->snapshot.shown;
        int count = screen->snapshot.count;
        const netif__info_t *uplink = NULL;
        bool onboard = false, usb = false;
        for (int i = 0; i < count; ++i) {
            if (list[i].uplink) uplink = &list[i];
            onboard |= list[i].kind == BRUCE_NETIF_ETHERNET;
            usb |= list[i].kind == BRUCE_NETIF_USB_ETHERNET;
            if (screen->snapshot.bridge && network_app__wired(list[i].kind))
                snprintf(screen->right[i], sizeof(screen->right[i]), "Bridged");
            else if (list[i].ip != 0) net__format_ipv4(list[i].ip, screen->right[i], sizeof(screen->right[i]));
            else snprintf(screen->right[i], sizeof(screen->right[i]), "%s", network_app__state(&list[i]));
            screen->choices[i] = (bruce_dialog_choice_t){
                .label = network_app__kind_label(list[i].kind),
                .icon_name = network_app__kind_icon(list[i].kind),
                .right_text = screen->right[i],
            };
        }
        if (uplink != NULL)
            snprintf(
                screen->message,
                sizeof(screen->message),
                "Internet over %s",
                network_app__kind_label(uplink->kind)
            );
        else
            snprintf(
                screen->message,
                sizeof(screen->message),
                count > 0 ? "Offline" : "No connections: Wi-Fi is off"
            );
        int choice = screen->snapshot.choice;
        netif__info_t chosen;
        snprintf(
            screen->uplink_label,
            sizeof(screen->uplink_label),
            "Internet over: %s",
            choice >= 0 && netif__get(choice, &chosen) == BRUCE_OK ? network_app__kind_label(chosen.kind)
                                                                   : "Auto"
        );
        size_t total = (size_t)count;
        screen->choices[total++] =
            (bruce_dialog_choice_t){.label = screen->uplink_label, .icon_name = "router-network"};
        size_t bridge_row = total;
        if (onboard && usb)
            screen->choices[total++] = (bruce_dialog_choice_t){
                .label = "Ethernet bridge", .right_text = screen->snapshot.bridge ? "On" : "Off",
            };
        screen->choices[total++] = (bruce_dialog_choice_t){.label = "Back"};

        bool changed = false;
        bruce_result_t result = network_app__choose(
            "Network", screen->message, screen->choices, total, &selected, &screen->snapshot, &changed
        );
        if (result == BRUCE_ERR_CANCELLED) break;
        if (result != BRUCE_OK) {
            exit_result = result;
            break;
        }
        if (changed) continue;
        if (selected == total - 1) break;
        if (selected == (size_t)count) network_app__show_error("Internet over", network_app__uplink_gui(), NULL);
        else if (selected == bridge_row) {
            result = netif__set_bridge(!screen->snapshot.bridge);
            if (result != BRUCE_OK)
                dialog__message(BRUCE_DIALOG_ERROR, "Ethernet bridge", network_app__bridge_error(result));
        }
        else (void)network_app__interface_gui(list[selected].id);
    }
    free(screen);
    return exit_result;
}
