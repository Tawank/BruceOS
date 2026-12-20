#include "network_internal.h"

#include <strings.h>

/* Sharing on an interface without a fixed address gives it 192.168.<50 + id>.1/24. */
#define NETWORK_APP__SHARE_SUBNET 50u

const char *network_app__kind_label(bruce_netif_kind_t kind) {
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

bool network_app__wired(bruce_netif_kind_t kind) {
    return kind == BRUCE_NETIF_USB_ETHERNET || kind == BRUCE_NETIF_ETHERNET;
}

const char *network_app__state(const netif__info_t *info) {
    if (info->uplink) return "internet";
    if (info->nat) return "sharing";
    return info->up ? "up" : "down";
}

/* An interface by name ("usb0") or by what it is ("wifi", "ap", "ethernet",
 * "cellular"); -1 if there is none. */
int network_app__find(const char *name, netif__info_t *out) {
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

/* Shares the uplink with the devices on `info`: a fixed address if it has
 * none, a DHCP server and NAT. Off undoes it; an access point keeps its own
 * address and DHCP server, as Wi-Fi started it. */
bruce_result_t network_app__share(const netif__info_t *info, bool on, const char **why) {
    bool ap = info->kind == BRUCE_NETIF_WIFI_AP;
    *why = NULL;
    if (info->kind == BRUCE_NETIF_CELLULAR) return BRUCE_ERR_UNSUPPORTED;
    if (!on) {
        bruce_result_t result = netif__set_nat(info->id, false);
        if (result == BRUCE_OK && !ap)
            result = netif__set_ipv4(info->id, NULL); /* Stops its DHCP server too. */
        return result;
    }
    if (info->uplink) {
        *why = "It carries the internet: prefer another connection first";
        return BRUCE_ERR_INVALID_STATE;
    }
    if (!info->up) {
        *why = ap                               ? "Start the access point first"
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

const char *network_app__error(bruce_result_t result) {
    switch (result) {
        case BRUCE_ERR_UNSUPPORTED: return "Not on this connection";
        case BRUCE_ERR_INVALID_STATE: return "Not in its current state";
        case BRUCE_ERR_INVALID_ARGUMENT: return "Not a valid address";
        case BRUCE_ERR_NOT_FOUND: return "The connection is gone";
        default: return result__to_string(result);
    }
}

const char *network_app__bridge_error(bruce_result_t error) {
    if (error == BRUCE_ERR_BUSY) return "Turn off Share internet on both Ethernet ports";
    if (error == BRUCE_ERR_UNSUPPORTED) return "Connect a USB adapter that supports promiscuous mode";
    return network_app__error(error);
}
