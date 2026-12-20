#include "network_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core_sdk/dialog.h"
#include "core_sdk/display.h"
#include "core_sdk/net.h"

static int network_app__prefix(uint32_t netmask) {
    int prefix = 0;
    while (prefix < 32 && (netmask & (0x80000000u >> prefix)) != 0) ++prefix;
    return prefix;
}

static uint32_t network_app__netmask(int prefix) {
    return prefix <= 0 ? 0 : prefix >= 32 ? 0xffffffffu : ~(0xffffffffu >> prefix);
}

/* "192.168.1.5/24", or "-" for none. */
void network_app__format_address(const netif__info_t *info, char *out, size_t capacity) {
    if (info->ip == 0) {
        snprintf(out, capacity, "-");
        return;
    }
    char ip[BRUCE_NET_IPV4_TEXT_MAX];
    net__format_ipv4(info->ip, ip, sizeof(ip));
    snprintf(out, capacity, "%s/%d", ip, network_app__prefix(info->netmask));
}

void network_app__format_ip(uint32_t address, char *out, size_t capacity) {
    if (address == 0) snprintf(out, capacity, "-");
    else net__format_ipv4(address, out, capacity);
}

void network_app__format_mac(const uint8_t mac[6], char *out, size_t capacity) {
    if ((mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0) snprintf(out, capacity, "-");
    else
        snprintf(
            out, capacity, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]
        );
}

/* "192.168.1.5/24" (no prefix: /24), gateway and DNS optional. */
bruce_result_t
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
        if (result != BRUCE_ERR_CANCELLED)
            dialog__message(BRUCE_DIALOG_ERROR, "Fixed address", network_app__error(result));
    }
}

bruce_result_t network_app__address_gui(const netif__info_t *info) {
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
