#include "network_app.h"
#include "network_devices.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "core_sdk/cellular.h"
#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/net.h"
#include "core_sdk/netif.h"
#include "core_sdk/result.h"
#include "core_sdk/runtime.h"
#include "core_sdk/stdio.h"
#include "core_sdk/usb.h"
#include "core_sdk/wifi.h"

/* "network": Bruce's interfaces (Wi-Fi, access point, Ethernet, mobile data),
 * which one carries the internet, fixed addresses, sharing the internet
 * through one, and the mobile data settings. Built on core_sdk/netif.h. */

#define NETWORK_APP__REFRESH_MS 1000u
/* Sharing on an interface without a fixed address gives it 192.168.<50 + id>.1/24. */
#define NETWORK_APP__SHARE_SUBNET 50u

static const char *network_app__kind_label(bruce_netif_kind_t kind) {
    switch (kind) {
        case BRUCE_NETIF_WIFI_STATION: return "Wi-Fi";
        case BRUCE_NETIF_WIFI_AP: return "Access point";
        case BRUCE_NETIF_USB_ETHERNET: return "USB Ethernet";
        case BRUCE_NETIF_ETHERNET: return "Ethernet";
        case BRUCE_NETIF_CELLULAR: return "Mobile data";
        case BRUCE_NETIF_OTHER: break;
    }
    return "Network";
}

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

static bool network_app__wired(bruce_netif_kind_t kind) {
    return kind == BRUCE_NETIF_USB_ETHERNET || kind == BRUCE_NETIF_ETHERNET;
}

static int network_app__prefix(uint32_t netmask) {
    int prefix = 0;
    while (prefix < 32 && (netmask & (0x80000000u >> prefix)) != 0) ++prefix;
    return prefix;
}

static uint32_t network_app__netmask(int prefix) {
    return prefix <= 0 ? 0 : prefix >= 32 ? 0xffffffffu : ~(0xffffffffu >> prefix);
}

/* "192.168.1.5/24", or "-" for none. */
static void network_app__format_address(const netif__info_t *info, char *out, size_t capacity) {
    if (info->ip == 0) {
        snprintf(out, capacity, "-");
        return;
    }
    char ip[BRUCE_NET_IPV4_TEXT_MAX];
    net__format_ipv4(info->ip, ip, sizeof(ip));
    snprintf(out, capacity, "%s/%d", ip, network_app__prefix(info->netmask));
}

static void network_app__format_ip(uint32_t address, char *out, size_t capacity) {
    if (address == 0) snprintf(out, capacity, "-");
    else net__format_ipv4(address, out, capacity);
}

static void network_app__format_mac(const uint8_t mac[6], char *out, size_t capacity) {
    if ((mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0) snprintf(out, capacity, "-");
    else
        snprintf(
            out, capacity, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]
        );
}

static const char *network_app__state(const netif__info_t *info) {
    if (info->uplink) return "internet";
    if (info->nat) return "sharing";
    return info->up ? "up" : "down";
}

/* An interface by name ("usb0") or by what it is ("wifi", "ap", "ethernet",
 * "cellular"); -1 if there is none. */
static int network_app__find(const char *name, netif__info_t *out) {
    netif__info_t list[BRUCE_NETIF_MAX];
    int count = netif__list(list, BRUCE_NETIF_MAX);
    for (int i = 0; i < count; ++i) {
        bruce_netif_kind_t kind = list[i].kind;
        bool match = strcasecmp(name, list[i].name) == 0 ||
                     ((strcasecmp(name, "wifi") == 0 || strcasecmp(name, "wlan") == 0) &&
                      kind == BRUCE_NETIF_WIFI_STATION) ||
                     (strcasecmp(name, "ap") == 0 && kind == BRUCE_NETIF_WIFI_AP) ||
                     ((strcasecmp(name, "ethernet") == 0 || strcasecmp(name, "eth") == 0) &&
                      network_app__wired(kind)) ||
                     ((strcasecmp(name, "cellular") == 0 || strcasecmp(name, "ppp") == 0) &&
                      kind == BRUCE_NETIF_CELLULAR);
        if (match) {
            *out = list[i];
            return list[i].id;
        }
    }
    return -1;
}

/* ---- Actions shared by the GUI and the CLI ------------------------------- */

/* Shares the uplink with the devices on `info`: a fixed address if it has
 * none, a DHCP server and NAT. Off undoes it; an access point keeps its own
 * address and DHCP server, as Wi-Fi started it. */
static const char *s_why; /* Why the last action failed, when the result alone can't say. */

static bruce_result_t network_app__share(const netif__info_t *info, bool on) {
    bool ap = info->kind == BRUCE_NETIF_WIFI_AP;
    s_why = NULL;
    if (info->kind == BRUCE_NETIF_CELLULAR) return BRUCE_ERR_UNSUPPORTED;
    if (!on) {
        bruce_result_t result = netif__set_nat(info->id, false);
        if (result == BRUCE_OK && !ap)
            result = netif__set_ipv4(info->id, NULL); /* Stops its DHCP server too. */
        return result;
    }
    if (info->uplink) {
        s_why = "It carries the internet: prefer another connection first";
        return BRUCE_ERR_INVALID_STATE;
    }
    if (!info->up) {
        s_why = ap                               ? "Start the access point first"
                : network_app__wired(info->kind) ? "Connect the cable first"
                                                 : "Connect it first";
        return BRUCE_ERR_INVALID_STATE;
    }
    bruce_result_t result = BRUCE_OK;
    if (!ap && (info->dhcp_client || info->ip == 0)) {
        uint32_t address = 0xc0a80001u | (uint32_t)((NETWORK_APP__SHARE_SUBNET + (unsigned)info->id) & 0xffu) << 8;
        const netif__ipv4_t fixed = {
            .ip = address,
            .netmask = 0xffffff00u,
            .gateway = address,
        };
        result = netif__set_ipv4(info->id, &fixed);
    }
    if (result == BRUCE_OK) result = netif__set_dhcp_server(info->id, true);
    if (result == BRUCE_OK) result = netif__set_nat(info->id, true);
    return result;
}

/* "192.168.1.5/24" (no prefix: /24), gateway and DNS optional. */
static bruce_result_t
network_app__parse_fixed(const char *address, const char *gateway, const char *dns, netif__ipv4_t *out) {
    char ip[BRUCE_NET_IPV4_TEXT_MAX + 4];
    snprintf(ip, sizeof(ip), "%s", address);
    int prefix = 24;
    char *slash = strchr(ip, '/');
    if (slash != NULL) {
        *slash = '\0';
        char *end = NULL;
        long value = strtol(slash + 1, &end, 10);
        if (end == slash + 1 || *end != '\0' || value < 1 || value > 30) return BRUCE_ERR_INVALID_ARGUMENT;
        prefix = (int)value;
    }
    *out = (netif__ipv4_t){.netmask = network_app__netmask(prefix)};
    if (net__parse_ipv4(ip, &out->ip) != BRUCE_OK) return BRUCE_ERR_INVALID_ARGUMENT;
    if (gateway != NULL && gateway[0] != '\0' && net__parse_ipv4(gateway, &out->gateway) != BRUCE_OK)
        return BRUCE_ERR_INVALID_ARGUMENT;
    if (dns != NULL && dns[0] != '\0' && net__parse_ipv4(dns, &out->dns) != BRUCE_OK)
        return BRUCE_ERR_INVALID_ARGUMENT;
    return BRUCE_OK;
}

static const char *network_app__error(bruce_result_t result) {
    switch (result) {
        case BRUCE_ERR_UNSUPPORTED: return "Not on this connection";
        case BRUCE_ERR_INVALID_STATE: return "Not in its current state";
        case BRUCE_ERR_INVALID_ARGUMENT: return "Not a valid address";
        case BRUCE_ERR_NOT_FOUND: return "The connection is gone";
        default: return result__to_string(result);
    }
}

/* ---- Mobile data --------------------------------------------------------- */

static const char *network_app__data_state(bruce_cellular_data_state_t state) {
    switch (state) {
        case BRUCE_CELLULAR_DATA_OFF: return "off";
        case BRUCE_CELLULAR_DATA_WAITING: return "waiting for the network";
        case BRUCE_CELLULAR_DATA_CONNECTING: return "connecting";
        case BRUCE_CELLULAR_DATA_CONNECTED: return "connected";
        case BRUCE_CELLULAR_DATA_FAILED: return "the modem could not start it";
    }
    return "";
}

static bruce_result_t network_app__data_poll(void *context, bool *out_complete) {
    const bruce_cellular_data_status_t *shown = context;
    bruce_cellular_data_status_t now;
    if (cellular__get_data_status(&now) != BRUCE_OK) return BRUCE_OK;
    *out_complete =
        now.enabled != shown->enabled || now.state != shown->state || strcmp(now.ip, shown->ip) != 0;
    return BRUCE_OK;
}

static int network_app__interface_gui(int id);

static int network_app__mobile_gui(void) {
    if (!cellular__is_available()) {
        dialog__message(BRUCE_DIALOG_INFO, "Mobile data", "This device has no cellular modem");
        return BRUCE_OK;
    }
    size_t selected = 0;
    for (;;) {
        bruce_cellular_data_status_t data;
        bruce_result_t result = cellular__get_data_status(&data);
        if (result != BRUCE_OK) return result;
        char data_label[32], apn_label[24 + BRUCE_CELLULAR_APN_MAX], message[64];
        snprintf(data_label, sizeof(data_label), "Mobile data: %s", data.enabled ? "ON" : "OFF");
        snprintf(apn_label, sizeof(apn_label), "APN: %s", data.apn[0] != '\0' ? data.apn : "automatic");
        snprintf(
            message,
            sizeof(message),
            "Status: %s%s%s",
            network_app__data_state(data.state),
            data.ip[0] != '\0' ? ", IP " : "",
            data.ip
        );
        netif__info_t link;
        int link_id = network_app__find("cellular", &link);
        bruce_dialog_choice_t choices[4];
        size_t count = 0;
        choices[count++] = (bruce_dialog_choice_t){.label = data_label, .value = "data"};
        choices[count++] = (bruce_dialog_choice_t){.label = apn_label, .value = "apn"};
        if (link_id >= 0 && link.up)
            choices[count++] = (bruce_dialog_choice_t){.label = "Connection", .value = "link"};
        choices[count++] = (bruce_dialog_choice_t){.label = "Back", .value = "back"};
        bool changed = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = network_app__data_poll,
            .poll_context = &data,
            .poll_interval_ms = NETWORK_APP__REFRESH_MS,
            .out_poll_complete = &changed,
        };
        if (selected >= count) selected = 0;
        result = dialog__choice_ex("Mobile data", message, choices, count, &selected, &options);
        if (result == BRUCE_ERR_CANCELLED) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (changed) continue;
        const char *action = choices[selected].value;
        if (strcmp(action, "back") == 0) return BRUCE_OK;
        if (strcmp(action, "data") == 0) {
            result = cellular__set_data(!data.enabled);
        } else if (strcmp(action, "link") == 0) {
            result = network_app__interface_gui(link_id);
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

/* "network mobile", "network mobile data on|off", "network mobile apn [name]". */
static int network_app__mobile_cli(int argc, char **argv) {
    if (!cellular__is_available()) {
        stdio__printf("This device has no cellular modem\n");
        return BRUCE_ERR_UNSUPPORTED;
    }
    const char *setting = argc > 0 ? argv[0] : NULL;
    const char *value = argc > 1 ? argv[1] : NULL;
    if (setting != NULL && strcmp(setting, "data") == 0 && value != NULL) {
        if (strcasecmp(value, "on") == 0) return cellular__set_data(true);
        if (strcasecmp(value, "off") == 0) return cellular__set_data(false);
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    if (setting != NULL && strcmp(setting, "apn") == 0) return cellular__set_apn(value != NULL ? value : "");
    if (setting != NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_cellular_data_status_t data;
    bruce_result_t result = cellular__get_data_status(&data);
    if (result != BRUCE_OK) return result;
    stdio__printf(
        "Mobile data: %s (%s)\nAPN: %s\n",
        data.enabled ? "on" : "off",
        network_app__data_state(data.state),
        data.apn[0] != '\0' ? data.apn : "automatic"
    );
    if (data.ip[0] != '\0') stdio__printf("Address: %s\n", data.ip);
    return BRUCE_OK;
}

/* ---- GUI ----------------------------------------------------------------- */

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

static void network_app__show_error(const char *title, bruce_result_t result) {
    if (result != BRUCE_OK && result != BRUCE_ERR_CANCELLED)
        dialog__message(BRUCE_DIALOG_ERROR, title, s_why != NULL ? s_why : network_app__error(result));
    s_why = NULL;
}

static bruce_result_t network_app__fixed_gui(const netif__info_t *info) {
    enum { ADDRESS, MASK, GATEWAY, DNS, FIELD_COUNT };
    const char *const labels[] = {"IP address", "Subnet mask", "Gateway", "DNS server"};
    static const bruce_dialog_choice_t presets[] = {
        {.label = "192.168.4.1/24",  .value = "192.168.4.1" },
        {.label = "192.168.0.1/24",  .value = "192.168.0.1" },
        {.label = "192.168.1.1/24",  .value = "192.168.1.1" },
        {.label = "192.168.77.1/24", .value = "192.168.77.1"},
        {.label = "192.168.50.1/24", .value = "192.168.50.1"},
        {.label = "10.42.0.1/24",    .value = "10.42.0.1"   },
        {.label = "Back"},
    };
    char values[FIELD_COUNT][BRUCE_NET_IPV4_TEXT_MAX] = {0};
    const uint32_t current[] = {
        info->ip != 0 ? info->ip : 0xc0a80132u,
        info->netmask != 0 ? info->netmask : 0xffffff00u,
        info->gateway,
        info->dns,
    };
    /* An AP advertises DNS from the uplink when internet sharing is enabled. */
    bool ap = info->kind == BRUCE_NETIF_WIFI_AP;
    bool show_presets = ap || network_app__wired(info->kind);
    size_t fields = ap ? DNS : FIELD_COUNT;
    for (size_t i = 0; i < fields; ++i) {
        if (current[i] != 0) net__format_ipv4(current[i], values[i], sizeof(values[i]));
    }

    size_t selected = 0;
    for (;;) {
        bruce_dialog_choice_t choices[FIELD_COUNT + 3];
        char rows[FIELD_COUNT][32];
        bool narrow = display__screen_width() < 200;
        for (size_t i = 0; i < fields; ++i) {
            const char *value = values[i][0] != '\0' ? values[i] : "None";
            if (narrow) {
                /* Keep the field name visible and let the selected row scroll. */
                snprintf(rows[i], sizeof(rows[i]), "%s  %.*s", labels[i], BRUCE_NET_IPV4_TEXT_MAX - 1, value);
                choices[i] = (bruce_dialog_choice_t){.label = rows[i]};
            } else {
                choices[i] = (bruce_dialog_choice_t){.label = labels[i], .right_text = value};
            }
        }
        size_t save = fields;
        if (show_presets) choices[save++] = (bruce_dialog_choice_t){.label = "Subnet presets"};
        choices[save] = (bruce_dialog_choice_t){.label = "Save"};
        choices[save + 1] = (bruce_dialog_choice_t){.label = "Cancel"};
        bruce_result_t result = dialog__choice_ex(
            "Fixed address", info->name, choices, save + 2, &selected, BRUCE_DIALOG_WINDOW
        );
        if (result != BRUCE_OK) return result;
        if (selected == save + 1) return BRUCE_ERR_CANCELLED;

        if (show_presets && selected == fields) {
            size_t preset = 0;
            result = dialog__choice_ex(
                "Subnet presets", info->name, presets, sizeof(presets) / sizeof(presets[0]),
                &preset, BRUCE_DIALOG_WINDOW
            );
            if (result == BRUCE_ERR_CANCELLED) continue;
            if (result != BRUCE_OK) return result;
            const char *address = presets[preset].value;
            if (address != NULL) {
                if (ap || strcmp(values[GATEWAY], values[ADDRESS]) == 0)
                    strlcpy(values[GATEWAY], address, sizeof(values[GATEWAY]));
                strlcpy(values[ADDRESS], address, sizeof(values[ADDRESS]));
                strlcpy(values[MASK], "255.255.255.0", sizeof(values[MASK]));
                selected = ADDRESS;
            }
            continue;
        }

        if (selected < fields) {
            char edited[BRUCE_NET_IPV4_TEXT_MAX];
            result = dialog__text_input(
                "Fixed address", labels[selected], values[selected], false, edited, sizeof(edited)
            );
            if (result == BRUCE_ERR_CANCELLED) continue;
            if (result != BRUCE_OK) return result;
            snprintf(values[selected], sizeof(values[selected]), "%s", edited);
            continue;
        }

        netif__ipv4_t fixed = {0};
        uint32_t *const addresses[] = {&fixed.ip, &fixed.netmask, &fixed.gateway, &fixed.dns};
        size_t field = 0;
        for (; field < fields; ++field) {
            if (values[field][0] == '\0' && field >= GATEWAY) continue;
            if (net__parse_ipv4(values[field], addresses[field]) != BRUCE_OK) break;
            if (field == ADDRESS && fixed.ip == 0) break;
            if (field == MASK && (fixed.netmask == 0 ||
                                  fixed.netmask != network_app__netmask(network_app__prefix(fixed.netmask)))) break;
        }
        if (field < fields) {
            dialog__message(BRUCE_DIALOG_ERROR, labels[field],
                            field == MASK ? "Enter a subnet mask such as 255.255.255.0" : "Enter a valid IPv4 address");
            selected = field;
            continue;
        }

        netif__info_t live;
        if (netif__get(info->id, &live) != BRUCE_OK || live.kind != info->kind ||
            strcmp(live.name, info->name) != 0 || memcmp(live.mac, info->mac, sizeof(live.mac)) != 0)
            return BRUCE_ERR_NOT_FOUND;
        result = netif__set_ipv4(info->id, &fixed);
        if (result == BRUCE_OK || result == BRUCE_ERR_NOT_FOUND) return result;
        network_app__show_error("Fixed address", result);
    }
}

static bruce_result_t network_app__address_gui(const netif__info_t *info) {
    if (info->kind == BRUCE_NETIF_WIFI_AP) return network_app__fixed_gui(info);
    const bruce_dialog_choice_t choices[] = {
        {.label = "Automatic (DHCP)", .value = "dhcp" },
        {.label = "Fixed address",    .value = "fixed"},
        {.label = "Back",             .value = "back" },
    };
    size_t selected = info->dhcp_client ? 0 : 1;
    bruce_result_t result = dialog__choice_ex("Address", NULL, choices, 3, &selected, BRUCE_DIALOG_WINDOW);
    if (result != BRUCE_OK || selected == 2) return BRUCE_OK;
    if (selected == 0) return netif__set_ipv4(info->id, NULL);
    return network_app__fixed_gui(info);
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
static int network_app__interface_gui(int id) {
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
        switch (rows[selected]) {
            case NETWORK_APP__ROW_INFO: break;
            case NETWORK_APP__ROW_UPLINK: result = netif__set_uplink(id); break;
            case NETWORK_APP__ROW_AUTO: result = netif__set_uplink(-1); break;
            case NETWORK_APP__ROW_ADDRESS: result = network_app__address_gui(info); break;
            case NETWORK_APP__ROW_SHARE: result = network_app__share(info, !info->nat); break;
            case NETWORK_APP__ROW_BACK: free(screen); return BRUCE_OK;
        }
        network_app__show_error(title, result);
    }
    free(screen);
    return exit_result;
}

/* No such interface yet: say how to get one. */
static int network_app__missing_gui(const char *name) {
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
            else network_app__show_error("Ethernet", result);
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

static const char *network_app__bridge_error(bruce_result_t error) {
    if (error == BRUCE_ERR_BUSY) return "Turn off Share internet on both Ethernet ports";
    if (error == BRUCE_ERR_UNSUPPORTED) return "Connect a USB adapter that supports promiscuous mode";
    return network_app__error(error);
}

/* Every interface, and which one carries the internet. */
static int network_app__list_gui(void) {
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
        if (selected == (size_t)count) network_app__show_error("Internet over", network_app__uplink_gui());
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

/* ---- CLI ----------------------------------------------------------------- */

static void network_app__print(const netif__info_t *info) {
    char address[24], gateway[BRUCE_NET_IPV4_TEXT_MAX], dns[BRUCE_NET_IPV4_TEXT_MAX], mac[18];
    network_app__format_address(info, address, sizeof(address));
    network_app__format_ip(info->gateway, gateway, sizeof(gateway));
    network_app__format_ip(info->dns, dns, sizeof(dns));
    network_app__format_mac(info->mac, mac, sizeof(mac));
    stdio__printf(
        "%-6s %-13s %-9s %-18s gw %-15s dns %-15s %s%s%s%s\n",
        info->name,
        network_app__kind_label(info->kind),
        network_app__state(info),
        address,
        gateway,
        dns,
        mac,
        info->dhcp_client ? " dhcp" : "",
        info->dhcp_server ? " dhcp-server" : "",
        info->nat ? " nat" : ""
    );
}

static int network_app__list_cli(void) {
    netif__info_t list[BRUCE_NETIF_MAX];
    int count = netif__list(list, BRUCE_NETIF_MAX);
    if (count == 0) stdio__printf("No connections (Wi-Fi is off)\n");
    for (int i = 0; i < count; ++i) network_app__print(&list[i]);
    int choice = netif__uplink_choice();
    netif__info_t chosen;
    if (choice >= 0 && netif__get(choice, &chosen) == BRUCE_OK)
        stdio__printf("Internet over: %s\n", chosen.name);
    else stdio__printf("Internet over: auto\n");
    return BRUCE_OK;
}

static bruce_result_t network_app__vlan_refresh(void *context, bool *complete) {
    const uint64_t *deadline = context;
    *complete = runtime__now() >= *deadline;
    return BRUCE_OK;
}

static bruce_result_t network_app__vlan_gui(const netif__info_t *port, netif__vlan_counters_t *counters) {
    enum { PAGE_SIZE = 12 };
    size_t page = 0, selected = 0;
    char message[BRUCE_NETIF_NAME_MAX + 3];
    snprintf(message, sizeof(message), "%s RX", port->name);
    for (;;) {
        bruce_dialog_choice_t choices[PAGE_SIZE + 5] = {
            {.label = "Tagged frames"},
            {.label = "Untagged frames"},
        };
        char labels[PAGE_SIZE][24], counts[PAGE_SIZE][11];
        char tagged[21], untagged[11];
        size_t distinct = 0, shown = 0;
        uint64_t tagged_total = 0;
        for (unsigned vid = 0; vid < BRUCE_NETIF_VLAN_ID_COUNT; ++vid) {
            uint32_t frames = counters->tagged[vid];
            if (frames == 0) continue;
            tagged_total += frames;
            size_t index = distinct++;
            if (index < page * PAGE_SIZE || shown == PAGE_SIZE) continue;
            if (vid == 0) snprintf(labels[shown], sizeof(labels[shown]), "VID 0 (priority)");
            else snprintf(labels[shown], sizeof(labels[shown]), "VLAN %u", vid);
            snprintf(counts[shown], sizeof(counts[shown]), "%" PRIu32, frames);
            choices[shown + 2] = (bruce_dialog_choice_t){.label = labels[shown], .right_text = counts[shown]};
            ++shown;
        }
        snprintf(tagged, sizeof(tagged), "%" PRIu64, tagged_total);
        snprintf(untagged, sizeof(untagged), "%" PRIu32, counters->untagged);
        choices[0].right_text = tagged;
        choices[1].right_text = untagged;

        size_t count = shown + 2;
        size_t previous = SIZE_MAX, next = SIZE_MAX;
        if (page != 0) {
            previous = count;
            choices[count++] = (bruce_dialog_choice_t){.label = "Previous page"};
        }
        if (distinct > (page + 1) * PAGE_SIZE) {
            next = count;
            choices[count++] = (bruce_dialog_choice_t){.label = "Next page"};
        }
        const size_t back = count;
        choices[count++] = (bruce_dialog_choice_t){.label = "Back"};

        uint64_t deadline = runtime__now() + NETWORK_APP__REFRESH_MS;
        bool refreshed = false;
        const bruce_dialog_options_t options = {
            .style = BRUCE_DIALOG_STYLE_WINDOW,
            .poll = network_app__vlan_refresh,
            .poll_context = &deadline,
            .poll_interval_ms = NETWORK_APP__REFRESH_MS,
            .out_poll_complete = &refreshed,
            .keep_input = true,
        };
        if (selected >= count) selected = back;
        bruce_result_t result = dialog__choice_ex("VLAN Monitor", message, choices, count,
                                                  &selected, &options);
        if (result == BRUCE_ERR_CANCELLED) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
        if (!refreshed) {
            if (selected == back) return BRUCE_OK;
            if (selected == previous) {
                --page;
                selected = 2;
            } else if (selected == next) {
                ++page;
                selected = 2;
            }
        }

        result = netif__vlan_counters(port->id, counters);
        if (result != BRUCE_OK) return result;
    }
}

static bruce_result_t network_app__vlan(bool gui, const char *name) {
    netif__info_t ports[BRUCE_NETIF_MAX];
    int count = netif__list(ports, BRUCE_NETIF_MAX);
    bruce_dialog_choice_t choices[BRUCE_NETIF_MAX + 1];
    size_t indices[BRUCE_NETIF_MAX];
    size_t available = 0, selected = 0;
    for (int i = 0; i < count; ++i) {
        if (!network_app__wired(ports[i].kind) || (name != NULL && strcmp(name, ports[i].name) != 0)) continue;
        if (ports[i].kind == BRUCE_NETIF_ETHERNET) selected = available;
        indices[available] = i;
        choices[available++] = (bruce_dialog_choice_t){
            .label = network_app__kind_label(ports[i].kind), .right_text = ports[i].name,
            .icon_name = "ethernet",
        };
    }

    if (available == 0) {
        const char *message = "Ethernet port unavailable";
        if (gui) dialog__message(BRUCE_DIALOG_ERROR, "VLAN Monitor", message);
        else stdio__printf("%s\n", message);
        return BRUCE_ERR_NOT_FOUND;
    }
    if (gui && available > 1) {
        choices[available] = (bruce_dialog_choice_t){.label = "Back"};
        bruce_result_t result = dialog__choice_ex("VLAN Monitor", "Select Ethernet port", choices,
                                                  available + 1, &selected, BRUCE_DIALOG_WINDOW);
        if (result == BRUCE_ERR_CANCELLED || (result == BRUCE_OK && selected == available)) return BRUCE_OK;
        if (result != BRUCE_OK) return result;
    }

    const netif__info_t *port = &ports[indices[selected]];
    netif__vlan_counters_t *counters = malloc(sizeof(*counters));
    if (counters == NULL) return BRUCE_ERR_NO_MEMORY;

    bruce_result_t result = netif__vlan_counters(port->id, counters);
    if (result == BRUCE_OK && gui) {
        result = network_app__vlan_gui(port, counters);
    } else if (result == BRUCE_OK) {
        uint64_t tagged = 0;
        for (unsigned vid = 0; vid < BRUCE_NETIF_VLAN_ID_COUNT; ++vid)
            tagged += counters->tagged[vid];
        stdio__printf("%s RX since boot\nTagged: %" PRIu64 "\nUntagged: %" PRIu32 "\n",
                      port->name, tagged, counters->untagged);
        for (unsigned vid = 0; vid < BRUCE_NETIF_VLAN_ID_COUNT; ++vid) {
            if (counters->tagged[vid] != 0)
                stdio__printf("VID %u: %" PRIu32 "\n", vid, counters->tagged[vid]);
        }
    }
    free(counters);
    if (result == BRUCE_ERR_NOT_FOUND || result == BRUCE_ERR_UNSUPPORTED) {
        const char *message = "Ethernet port unavailable";
        if (gui) dialog__message(BRUCE_DIALOG_ERROR, "VLAN Monitor", message);
        else stdio__printf("%s\n", message);
    }
    return result;
}

static void network_app__usage(void) {
    stdio__printf(
        "Usage: network [list]\n"
        "       network info [<connection>]\n"
        "       network uplink [<connection>|auto]\n"
        "       network ip <connection> dhcp | <ip>[/prefix] [gateway] [dns]\n"
        "       network share <connection> on|off\n"
        "       network bridge on|off\n"
        "       network vlan [eth0|usb0]\n"
        "       network mobile [data on|off | apn [name]]\n"
        "A connection is a name from the list (wlan0, ap0, eth0, usb0, ppp0)\n"
        "or wifi, ap, ethernet, cellular. In the GUI, network info <connection>\n"
        "opens its screen, and network info or network list the connections.\n"
    );
}

static int network_app__cli(int argc, char **argv) {
    const char *command = argc > 1 ? argv[1] : "list";
    if (strcmp(command, "list") == 0 || (strcmp(command, "info") == 0 && argc == 2))
        return network_app__list_cli();
    if (strcmp(command, "mobile") == 0) return network_app__mobile_cli(argc - 2, argv + 2);
    if (strcmp(command, "bridge") == 0 && argc == 3) {
        bool enable = strcasecmp(argv[2], "on") == 0;
        if (!enable && strcasecmp(argv[2], "off") != 0) return BRUCE_ERR_INVALID_ARGUMENT;
        bruce_result_t result = netif__set_bridge(enable);
        if (result != BRUCE_OK) stdio__printf("%s\n", network_app__bridge_error(result));
        return result;
    }
    if (strcmp(command, "uplink") == 0 && argc == 2) return network_app__list_cli();
    if (strcmp(command, "uplink") == 0 && argc == 3 && strcasecmp(argv[2], "auto") == 0)
        return netif__set_uplink(-1);
    bool known = strcmp(command, "info") == 0 || strcmp(command, "uplink") == 0 ||
                 strcmp(command, "ip") == 0 || strcmp(command, "share") == 0;
    if (!known || argc < 3) {
        network_app__usage();
        return strcmp(command, "help") == 0 || strcmp(command, "-h") == 0 || strcmp(command, "--help") == 0
                   ? BRUCE_OK
                   : BRUCE_ERR_INVALID_ARGUMENT;
    }
    netif__info_t info;
    if (network_app__find(argv[2], &info) < 0) {
        stdio__printf("No connection %s\n", argv[2]);
        return BRUCE_ERR_NOT_FOUND;
    }
    bruce_result_t result = BRUCE_ERR_INVALID_ARGUMENT;
    if (strcmp(command, "info") == 0) {
        network_app__print(&info);
        return BRUCE_OK;
    }
    if (strcmp(command, "uplink") == 0) {
        result = netif__set_uplink(info.id);
    } else if (strcmp(command, "ip") == 0 && argc >= 4) {
        if (strcmp(argv[3], "dhcp") == 0) {
            result = netif__set_ipv4(info.id, NULL);
        } else {
            netif__ipv4_t fixed;
            result = network_app__parse_fixed(
                argv[3], argc > 4 ? argv[4] : NULL, argc > 5 ? argv[5] : NULL, &fixed
            );
            if (result == BRUCE_OK) result = netif__set_ipv4(info.id, &fixed);
        }
    } else if (strcmp(command, "share") == 0 && argc >= 4) {
        if (strcasecmp(argv[3], "on") == 0) result = network_app__share(&info, true);
        else if (strcasecmp(argv[3], "off") == 0) result = network_app__share(&info, false);
    }
    if (result != BRUCE_OK) stdio__printf("%s\n", s_why != NULL ? s_why : network_app__error(result));
    return result;
}

/* The GUI has screens for "network [list]", "network info [<connection>]",
 * "network devices", "network mobile", and "network vlan". */
int network_app_main(int argc, char **argv) {
    const char *command = argc > 1 ? argv[1] : "list";
    bool list = strcmp(command, "list") == 0 && argc <= 2;
    bool info = strcmp(command, "info") == 0 && argc <= 3;
    bool mobile = strcmp(command, "mobile") == 0 && argc == 2;
    if (strcmp(command, "vlan") == 0 && argc <= 3)
        return network_app__vlan(runtime__is_gui_requested(), argc == 3 ? argv[2] : NULL);
    if (runtime__is_gui_requested() && strcmp(command, "devices") == 0 && argc == 2)
        return network_devices__show();
    if (!runtime__is_gui_requested() || !(list || info || mobile)) return network_app__cli(argc, argv);
    if (mobile) return network_app__mobile_gui();
    if (list || argc < 3) return network_app__list_gui();
    netif__info_t found;
    int id = network_app__find(argv[2], &found);
    return id >= 0 ? network_app__interface_gui(id) : network_app__missing_gui(argv[2]);
}
