#include "network_internal.h"

#include <string.h>
#include <strings.h>

#include "core_sdk/net.h"
#include "core_sdk/stdio.h"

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

int network_app__cli(int argc, char **argv) {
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

    const char *why = NULL;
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
        if (strcasecmp(argv[3], "on") == 0) result = network_app__share(&info, true, &why);
        else if (strcasecmp(argv[3], "off") == 0) result = network_app__share(&info, false, &why);
    }
    if (result != BRUCE_OK) stdio__printf("%s\n", why != NULL ? why : network_app__error(result));
    return result;
}
