#include "network.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>

#include "bruce_lwip_hooks.h"
#include "core_sdk/permission.h"
#include "dhcpserver/dhcpserver.h"
#include "dhcpserver/dhcpserver_options.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_timer.h"
#include "ethernet.h"
#include "ethernet_bridge.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/def.h"
#include "lwip/etharp.h"
#include "mdns.h"
#include "neighbor_dns.h"

static const char *const TAG = "network";

/* One registered interface. Slots are the ids core_sdk/netif.h gives out. */
typedef struct {
    esp_netif_t *netif;
    bruce_netif_kind_t kind;
    char name[BRUCE_NETIF_NAME_MAX];
    bool (*online)(void);
    /* lwIP keeps one set of DNS servers: each interface's own, learned when it
     * got its address, go back in when it becomes the route. */
    esp_netif_dns_info_t dns[2];
    bool has_dns;
    /* Our DHCP server, on an interface esp-netif made a DHCP client. An access
     * point has esp-netif's own. */
    dhcps_t *dhcps;
} network__entry_t;

static StaticSemaphore_t s_network_mutex_storage;
static SemaphoreHandle_t s_network_mutex;
static portMUX_TYPE s_network_init_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_network_initialized;

static network__entry_t s_entries[BRUCE_NETIF_MAX];
static int s_pinned = -1; /* netif__set_uplink(), or -1. */
static int s_nat = -1;    /* The inside interface, or -1. */
static bool s_forwarding;
static volatile bool s_forward_allowed; /* Read by lwIP for every forwarded packet. */
static esp_netif_t *s_route;            /* Last one logged. */

typedef struct {
    esp_netif_t *netif;
    esp_netif_ip_info_t address;
    bool dhcp;
} network__bridge_port_t;

static network__bridge_port_t s_bridge_ports[2];
static bool s_bridge_usb_ready;

static portMUX_TYPE s_leases_mux = portMUX_INITIALIZER_UNLOCKED;
typedef struct {
    netif__lease_t lease;
    char hostname[BRUCE_NETIF_HOSTNAME_MAX];
} network__lease_t;

static network__lease_t s_leases[BRUCE_NETIF_LEASES_MAX];
static int s_lease_count;

/* Only one short-lived mDNS session at a time. Unregister a removed link
 * before its driver destroys the esp-netif. */
static bool s_classifying;
static esp_netif_t *s_classify_netif;

static void network__lock(void) { xSemaphoreTake(s_network_mutex, portMAX_DELAY); }
static void network__unlock(void) { xSemaphoreGive(s_network_mutex); }

/* esp-netif and lwIP keep addresses in network byte order. */
static uint32_t network__host(uint32_t address) { return lwip_ntohl(address); }
static uint32_t network__net(uint32_t address) { return lwip_htonl(address); }

/* ---- Hooks ---------------------------------------------------------------- */

int network__ip4_canforward(struct pbuf *packet, uint32_t destination) {
    (void)packet;
    (void)destination;
    return s_forward_allowed ? -1 : 0;
}

static void network__update_forwarding_locked(void) { s_forward_allowed = s_forwarding || s_nat >= 0; }

/* ---- Leases --------------------------------------------------------------- */

static void network__record_lease(int id, uint32_t ip, const uint8_t mac[6], const char *hostname) {
    portENTER_CRITICAL(&s_leases_mux);
    int at = 0;
    while (at < s_lease_count && (s_leases[at].lease.netif != id ||
                                 memcmp(s_leases[at].lease.mac, mac, 6) != 0)) ++at;
    char saved_hostname[BRUCE_NETIF_HOSTNAME_MAX] = {0};
    if (hostname != NULL && hostname[0] != '\0') strlcpy(saved_hostname, hostname, sizeof(saved_hostname));
    else if (at < s_lease_count) memcpy(saved_hostname, s_leases[at].hostname, sizeof(saved_hostname));
    if (at == s_lease_count && s_lease_count == BRUCE_NETIF_LEASES_MAX) at = 0; /* Push out the oldest. */
    if (at < s_lease_count) {
        memmove(&s_leases[at], &s_leases[at + 1], (size_t)(s_lease_count - at - 1) * sizeof(s_leases[0]));
        --s_lease_count;
    }
    network__lease_t *entry = &s_leases[s_lease_count++];
    entry->lease.netif = id;
    entry->lease.ip = ip;
    memcpy(entry->lease.mac, mac, 6);
    memcpy(entry->hostname, saved_hostname, sizeof(entry->hostname));
    portEXIT_CRITICAL(&s_leases_mux);
}

static void network__forget_leases(int id) {
    portENTER_CRITICAL(&s_leases_mux);
    int kept = 0;
    for (int i = 0; i < s_lease_count; ++i) {
        if (s_leases[i].lease.netif != id) s_leases[kept++] = s_leases[i];
    }
    s_lease_count = kept;
    portEXIT_CRITICAL(&s_leases_mux);
}

/* Our servers' new leases, on lwIP's thread. */
static void network__dhcps_lease(void *arg, u8_t client_ip[4], u8_t client_mac[6]) {
    uint32_t ip = (uint32_t)client_ip[0] << 24 | (uint32_t)client_ip[1] << 16 | (uint32_t)client_ip[2] << 8 |
                  client_ip[3];
    int id = (int)(intptr_t)arg;
    char hostname[BRUCE_NETIF_HOSTNAME_MAX] = {0};
#if CONFIG_LWIP_DHCPS_REPORT_CLIENT_HOSTNAME
    (void)dhcps_get_hostname_on_mac(s_entries[id].dhcps, client_mac, hostname, sizeof(hostname));
#endif
    network__record_lease(id, ip, client_mac, hostname);
}

/* ---- Registry ------------------------------------------------------------- */

static int network__find_locked(esp_netif_t *netif) {
    for (int i = 0; netif != NULL && i < BRUCE_NETIF_MAX; ++i) {
        if (s_entries[i].netif == netif) return i;
    }
    return -1;
}

static network__entry_t *network__entry_locked(int id) {
    return id >= 0 && id < BRUCE_NETIF_MAX && s_entries[id].netif != NULL ? &s_entries[id] : NULL;
}

static bool network__has_address(esp_netif_t *netif, esp_netif_ip_info_t *info) {
    return esp_netif_is_netif_up(netif) && esp_netif_get_ip_info(netif, info) == ESP_OK && info->ip.addr != 0;
}

static bool network__online_locked(const network__entry_t *entry) {
    esp_netif_ip_info_t info;
    return network__has_address(entry->netif, &info) && (entry->online == NULL || entry->online());
}

static bool network__serves(const network__entry_t *entry) {
    esp_netif_dhcp_status_t status = ESP_NETIF_DHCP_STOPPED;
    if (entry->dhcps != NULL) return true;
    return (esp_netif_get_flags(entry->netif) & ESP_NETIF_DHCP_SERVER) &&
           esp_netif_dhcps_get_status(entry->netif, &status) == ESP_OK && status == ESP_NETIF_DHCP_STARTED;
}

static bool network__bridged_locked(const network__entry_t *entry) {
    return entry->netif == s_bridge_ports[0].netif || entry->netif == s_bridge_ports[1].netif;
}

/* What can carry the default route: online, with a gateway, serving nobody. */
static bool network__can_route_locked(const network__entry_t *entry) {
    esp_netif_ip_info_t info;
    if (entry->kind == BRUCE_NETIF_WIFI_AP || network__bridged_locked(entry) || network__serves(entry) ||
        !network__online_locked(entry))
        return false;
    return entry->kind == BRUCE_NETIF_CELLULAR ||
           (esp_netif_get_ip_info(entry->netif, &info) == ESP_OK && info.gw.addr != 0 &&
            info.gw.addr != info.ip.addr);
}

static int network__rank(bruce_netif_kind_t kind) {
    switch (kind) {
        case BRUCE_NETIF_USB_ETHERNET:
        case BRUCE_NETIF_ETHERNET: return 3;
        case BRUCE_NETIF_WIFI_STATION: return 2;
        case BRUCE_NETIF_CELLULAR: return 1;
        default: return 0;
    }
}

static int network__pick_locked(void) {
    if (network__entry_locked(s_pinned) && network__can_route_locked(&s_entries[s_pinned])) return s_pinned;
    int best = -1;
    for (int i = 0; i < BRUCE_NETIF_MAX; ++i) {
        if (s_entries[i].netif == NULL || !network__can_route_locked(&s_entries[i])) continue;
        if (best < 0 || network__rank(s_entries[i].kind) > network__rank(s_entries[best].kind)) best = i;
    }
    return best;
}

typedef struct {
    dhcps_t *dhcps;
    ip_addr_t dns;
} network__dns_offer_t;

static esp_err_t network__dhcps_dns_in_lwip(void *context) {
    network__dns_offer_t *offer = context;
    dhcps_offer_t enabled = OFFER_DNS;
    (void)dhcps_set_option_info(offer->dhcps, DOMAIN_NAME_SERVER, &enabled, sizeof(enabled));
    return dhcps_dns_setserver(offer->dhcps, &offer->dns) == ERR_OK ? ESP_OK : ESP_FAIL;
}

static bool network__dns_is_set(const esp_netif_dns_info_t *dns) {
    return dns->ip.type == ESP_IPADDR_TYPE_V4 && dns->ip.u_addr.ip4.addr != 0;
}

static esp_netif_dns_info_t *network__client_dns_locked(int uplink) {
    if (uplink < 0) return NULL;
    esp_netif_dns_info_t *dns = s_entries[uplink].dns;
    if (network__dns_is_set(&dns[0])) return &dns[0];
    return network__dns_is_set(&dns[1]) ? &dns[1] : NULL;
}

/* Devices on our DHCP servers ask the uplink's DNS server. */
static void network__offer_dns_locked(esp_netif_dns_info_t *dns) {
    for (int i = 0; i < BRUCE_NETIF_MAX; ++i) {
        network__entry_t *entry = &s_entries[i];
        if (entry->netif == NULL) continue;
        if (entry->dhcps != NULL) {
            network__dns_offer_t offer = {.dhcps = entry->dhcps};
            offer.dns.type = IPADDR_TYPE_V4;
            ip_addr_set_ip4_u32(&offer.dns, dns->ip.u_addr.ip4.addr);
            (void)esp_netif_tcpip_exec(network__dhcps_dns_in_lwip, &offer);
        } else if (network__serves(entry)) {
            /* An access point's own server takes it as the interface's DNS. */
            (void)esp_netif_set_dns_info(entry->netif, ESP_NETIF_DNS_MAIN, dns);
        }
    }
}

static esp_netif_t *network__route_locked(bool refresh_dns) {
    int id = network__pick_locked();
    esp_netif_t *route = id >= 0 ? s_entries[id].netif : NULL;
    if (route == NULL) {
        if (s_bridge_ports[0].netif != NULL) ethernet_bridge__clear_default();
        return NULL;
    }
    bool changed = esp_netif_get_default_netif() != route;
    if (changed) (void)esp_netif_set_default_netif(route);
    if (changed || refresh_dns || route != s_route) {
        if (network__dns_is_set(&s_entries[id].dns[0]))
            (void)esp_netif_set_dns_info(route, ESP_NETIF_DNS_MAIN, &s_entries[id].dns[0]);
        if (network__dns_is_set(&s_entries[id].dns[1]))
            (void)esp_netif_set_dns_info(route, ESP_NETIF_DNS_BACKUP, &s_entries[id].dns[1]);
        esp_netif_dns_info_t *dns = network__client_dns_locked(id);
        if (dns != NULL) network__offer_dns_locked(dns);
    }
    if (route != s_route) {
        s_route = route;
        ESP_LOGW(TAG, "internet now goes over %s", s_entries[id].name);
    }
    return route;
}

esp_netif_t *network__update_route(void) {
    if (network__init() != BRUCE_OK) return NULL;
    network__lock();
    esp_netif_t *route = network__route_locked(false);
    network__unlock();
    return route;
}

static void network__learn_dns_locked(network__entry_t *entry) {
    entry->has_dns = esp_netif_get_dns_info(entry->netif, ESP_NETIF_DNS_MAIN, &entry->dns[0]) == ESP_OK &&
                     entry->dns[0].ip.u_addr.ip4.addr != 0;
    if (esp_netif_get_dns_info(entry->netif, ESP_NETIF_DNS_BACKUP, &entry->dns[1]) != ESP_OK)
        memset(&entry->dns[1], 0, sizeof(entry->dns[1]));
}

static void network__ip_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    (void)base;
    network__lock();
    switch (id) {
        case IP_EVENT_STA_GOT_IP:
        case IP_EVENT_ETH_GOT_IP:
        case IP_EVENT_PPP_GOT_IP:
        case IP_EVENT_CUSTOM_GOT_IP: {
            /* DHCP just set lwIP's DNS servers to this interface's. */
            int found = network__find_locked(((ip_event_got_ip_t *)data)->esp_netif);
            if (found >= 0) network__learn_dns_locked(&s_entries[found]);
            /* Put the route's own back, should that have been another. */
            (void)network__route_locked(true);
            break;
        }
        case IP_EVENT_ASSIGNED_IP_TO_CLIENT: {
            const ip_event_assigned_ip_to_client_t *client = data;
            int found = network__find_locked(client->esp_netif);
            const char *hostname = NULL;
#if CONFIG_LWIP_DHCPS_REPORT_CLIENT_HOSTNAME
            hostname = client->hostname;
#endif
            if (found >= 0) network__record_lease(found, network__host(client->ip.addr), client->mac, hostname);
            break;
        }
        case IP_EVENT_TX_RX:
        case IP_EVENT_GOT_IP6: break;
        default: (void)network__route_locked(false); break; /* Lost an address, went up or down. */
    }
    network__unlock();
}

bruce_result_t network__init(void) {
    if (s_network_mutex == NULL) {
        portENTER_CRITICAL(&s_network_init_mux);
        if (s_network_mutex == NULL) {
            s_network_mutex = xSemaphoreCreateMutexStatic(&s_network_mutex_storage);
        }
        portEXIT_CRITICAL(&s_network_init_mux);
    }

    xSemaphoreTake(s_network_mutex, portMAX_DELAY);
    if (s_network_initialized) {
        xSemaphoreGive(s_network_mutex);
        return BRUCE_OK;
    }

    esp_err_t err = esp_netif_init();
    /* The default loop carries netif, DHCP and HTTP client events; it stays,
     * since Wi-Fi and mobile data come and go independently. */
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) err = esp_event_loop_create_default();
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE)
        err = esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, network__ip_event, NULL);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        xSemaphoreGive(s_network_mutex);
        return BRUCE_ERR_IO;
    }
    s_network_initialized = true;
    xSemaphoreGive(s_network_mutex);
    return BRUCE_OK;
}

int network__register(esp_netif_t *netif, bruce_netif_kind_t kind, const char *name, bool (*online)(void)) {
    if (netif == NULL || name == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t result = network__init();
    if (result != BRUCE_OK) return result;
    network__lock();
    int id = network__find_locked(netif);
    for (int i = 0; id < 0 && i < BRUCE_NETIF_MAX; ++i) {
        if (s_entries[i].netif == NULL) id = i;
    }
    if (id >= 0 && s_entries[id].netif == NULL) {
        s_entries[id] = (network__entry_t){.netif = netif, .kind = kind, .online = online};
        strlcpy(s_entries[id].name, name, sizeof(s_entries[id].name));
    }
    network__unlock();
    if (id < 0) ESP_LOGE(TAG, "no room for %s", name);
    return id >= 0 ? id : BRUCE_ERR_RESOURCE_LIMIT;
}

static esp_err_t network__dhcps_stop_in_lwip(void *context) {
    network__entry_t *entry = context;
    struct netif *lwip = esp_netif_get_netif_impl(entry->netif);
    if (lwip != NULL) (void)dhcps_stop(entry->dhcps, lwip);
    dhcps_delete(entry->dhcps);
    entry->dhcps = NULL;
    return ESP_OK;
}

static bruce_result_t network__nat_locked(int id, bool enable) {
    if (!enable) {
        if (s_nat != id) return BRUCE_OK;
        (void)esp_netif_napt_disable(s_entries[id].netif);
        s_nat = -1;
    } else if (s_nat != id) {
        if (s_nat >= 0) (void)esp_netif_napt_disable(s_entries[s_nat].netif);
        s_nat = -1;
        esp_err_t err = esp_netif_napt_enable(s_entries[id].netif);
        network__update_forwarding_locked();
        if (err == ESP_ERR_NOT_SUPPORTED) return BRUCE_ERR_UNSUPPORTED;
        if (err != ESP_OK) return BRUCE_ERR_IO;
        s_nat = id;
    }
    network__update_forwarding_locked();
    return BRUCE_OK;
}

static esp_err_t network__restore_bridge_port(const network__bridge_port_t *port) {
    if (port->dhcp) return esp_netif_dhcpc_start(port->netif);
    return esp_netif_set_ip_info(port->netif, &port->address);
}

static bruce_result_t network__stop_bridge_locked(void) {
    if (s_bridge_ports[0].netif == NULL) return BRUCE_OK;
    if (ethernet_bridge__set(NULL, NULL) != ESP_OK) return BRUCE_ERR_IO;
    (void)ethernet__set_promiscuous(false);
    bruce_result_t result = BRUCE_OK;
    for (size_t i = 0; i < 2; ++i) {
        if (network__restore_bridge_port(&s_bridge_ports[i]) != ESP_OK) result = BRUCE_ERR_IO;
        s_bridge_ports[i] = (network__bridge_port_t){0};
    }
    (void)network__route_locked(true);
    return result;
}

void network__bridge_usb_ready(bool ready) {
    if (s_network_mutex == NULL) return;
    network__lock();
    s_bridge_usb_ready = ready;
    if (!ready) (void)network__stop_bridge_locked();
    network__unlock();
}

void network__wifi_ap_stopped(esp_netif_t *netif) {
    network__lock();
    int id = network__find_locked(netif);
    if (id >= 0) {
        (void)network__nat_locked(id, false);
        network__forget_leases(id);
    }
    network__unlock();
}

void network__unregister(esp_netif_t *netif) {
    if (s_network_mutex == NULL) return;
    network__lock();
    int id = network__find_locked(netif);
    if (id >= 0) {
        if (s_classify_netif == netif) {
            (void)mdns_unregister_netif(netif);
            s_classify_netif = NULL;
        }
        if (network__bridged_locked(&s_entries[id])) (void)network__stop_bridge_locked();
        (void)network__nat_locked(id, false);
        if (s_entries[id].dhcps != NULL)
            (void)esp_netif_tcpip_exec(network__dhcps_stop_in_lwip, &s_entries[id]);
        if (s_pinned == id) s_pinned = -1;
        if (s_route == netif) s_route = NULL;
        s_entries[id] = (network__entry_t){0};
        network__forget_leases(id);
        (void)network__route_locked(true);
    }
    network__unlock();
}

bool network__ethernet_online(bool uplink_only) {
    if (s_network_mutex == NULL) return false;
    bool found = false;
    network__lock();
    esp_netif_t *uplink = uplink_only ? esp_netif_get_default_netif() : NULL;
    for (int i = 0; !found && i < BRUCE_NETIF_MAX; ++i) {
        const network__entry_t *entry = &s_entries[i];
        found = entry->netif != NULL &&
                (entry->kind == BRUCE_NETIF_USB_ETHERNET || entry->kind == BRUCE_NETIF_ETHERNET) &&
                (!uplink_only || entry->netif == uplink) && network__can_route_locked(entry);
    }
    network__unlock();
    return found;
}

/* ---- core_sdk/netif.h ----------------------------------------------------- */

static void network__info_locked(int id, netif__info_t *out) {
    const network__entry_t *entry = &s_entries[id];
    *out = (netif__info_t){.id = id, .kind = entry->kind};
    strlcpy(out->name, entry->name, sizeof(out->name));
    if (entry->kind != BRUCE_NETIF_CELLULAR) (void)esp_netif_get_mac(entry->netif, out->mac);
    esp_netif_dhcp_status_t status = ESP_NETIF_DHCP_STOPPED;
    out->dhcp_client = (esp_netif_get_flags(entry->netif) & ESP_NETIF_DHCP_CLIENT) &&
                       esp_netif_dhcpc_get_status(entry->netif, &status) == ESP_OK &&
                       status == ESP_NETIF_DHCP_STARTED;
    esp_netif_ip_info_t info;
    bool has_ip = esp_netif_get_ip_info(entry->netif, &info) == ESP_OK && info.ip.addr != 0;
    /* The AP netif can keep its address and up flag in station-only mode. */
    bool running = entry->kind != BRUCE_NETIF_WIFI_AP || (entry->online != NULL && entry->online());
    out->up = running && has_ip && esp_netif_is_netif_up(entry->netif);
    if (has_ip && (out->up || !out->dhcp_client)) {
        out->ip = network__host(info.ip.addr);
        out->netmask = network__host(info.netmask.addr);
        out->gateway = network__host(info.gw.addr);
    }
    esp_netif_dns_info_t dns;
    if (entry->has_dns) out->dns = network__host(entry->dns[0].ip.u_addr.ip4.addr);
    else if (out->up && esp_netif_get_dns_info(entry->netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK)
        out->dns = network__host(dns.ip.u_addr.ip4.addr);
    out->dhcp_server = running && network__serves(entry);
    out->nat = s_nat == id;
    out->uplink = out->up && esp_netif_get_default_netif() == entry->netif;
}

int netif__list(netif__info_t *out, size_t capacity) {
    if (out == NULL && capacity > 0) return BRUCE_ERR_INVALID_ARGUMENT;
    if (s_network_mutex == NULL) return 0;
    int count = 0;
    network__lock();
    for (int i = 0; i < BRUCE_NETIF_MAX && (size_t)count < capacity; ++i) {
        if (s_entries[i].netif != NULL) network__info_locked(i, &out[count++]);
    }
    network__unlock();
    return count;
}

bruce_result_t netif__get(int id, netif__info_t *out) {
    if (out == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (s_network_mutex == NULL) return BRUCE_ERR_NOT_FOUND;
    network__lock();
    bool found = network__entry_locked(id) != NULL;
    if (found) network__info_locked(id, out);
    network__unlock();
    return found ? BRUCE_OK : BRUCE_ERR_NOT_FOUND;
}

bool netif__ethernet_link(int id, unsigned *speed_mbps, bool *full_duplex) {
    if (s_network_mutex == NULL || speed_mbps == NULL || full_duplex == NULL) return false;
    network__lock();
    const network__entry_t *entry = network__entry_locked(id);
    bool available = entry != NULL && entry->kind == BRUCE_NETIF_ETHERNET &&
                     ethernet__link_info(entry->netif, speed_mbps, full_duplex);
    network__unlock();
    return available;
}

bruce_result_t netif__vlan_counters(int id, netif__vlan_counters_t *out) {
    if (out == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (s_network_mutex == NULL) return BRUCE_ERR_NOT_FOUND;
    network__lock();
    const network__entry_t *entry = network__entry_locked(id);
    bruce_result_t result = entry != NULL ? ethernet_bridge__vlan_counters(entry->kind, out) : BRUCE_ERR_NOT_FOUND;
    network__unlock();
    return result;
}

int netif__uplink(void) {
    if (s_network_mutex == NULL) return -1;
    network__lock();
    esp_netif_t *route = esp_netif_get_default_netif();
    int id = network__find_locked(route);
    esp_netif_ip_info_t info;
    if (id >= 0 && !network__has_address(route, &info)) id = -1;
    network__unlock();
    return id;
}

int netif__uplink_choice(void) { return s_pinned; }

/* Permission, then the registry's lock and the entry. Unlocks on failure. */
static bruce_result_t network__begin(int id, network__entry_t **out) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_NETWORK);
    if (result == BRUCE_OK) result = network__init();
    if (result != BRUCE_OK) return result;
    network__lock();
    *out = network__entry_locked(id);
    if (*out != NULL && !network__bridged_locked(*out)) return BRUCE_OK;
    network__unlock();
    return *out == NULL ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_BUSY;
}

/* Permission and the registry's lock, for calls on no one interface. */
static bruce_result_t network__begin_any(void) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_NETWORK);
    if (result == BRUCE_OK) result = network__init();
    if (result == BRUCE_OK) network__lock();
    return result;
}

bool netif__bridge_enabled(void) {
    if (s_network_mutex == NULL) return false;
    network__lock();
    bool enabled = s_bridge_ports[0].netif != NULL;
    network__unlock();
    return enabled;
}

static bruce_result_t network__start_bridge_locked(void) {
    if (s_bridge_ports[0].netif != NULL) return BRUCE_OK;
    if (!ethernet__bridge_available() || !s_bridge_usb_ready) return BRUCE_ERR_UNSUPPORTED;

    network__bridge_port_t ports[2] = {0};
    for (int i = 0; i < BRUCE_NETIF_MAX; ++i) {
        network__entry_t *entry = &s_entries[i];
        if (entry->netif == NULL) continue;
        if (entry->kind != BRUCE_NETIF_ETHERNET && entry->kind != BRUCE_NETIF_USB_ETHERNET) continue;
        if (s_nat == i || network__serves(entry)) return BRUCE_ERR_BUSY;
        size_t index = entry->kind == BRUCE_NETIF_ETHERNET ? 0 : 1;
        esp_netif_dhcp_status_t status;
        if (esp_netif_get_ip_info(entry->netif, &ports[index].address) != ESP_OK ||
            esp_netif_dhcpc_get_status(entry->netif, &status) != ESP_OK) return BRUCE_ERR_IO;
        ports[index].netif = entry->netif;
        ports[index].dhcp = status != ESP_NETIF_DHCP_STOPPED;
    }
    if (ports[0].netif == NULL || ports[1].netif == NULL) return BRUCE_ERR_NOT_FOUND;
    if (!ethernet__set_promiscuous(true)) return BRUCE_ERR_IO;

    const esp_netif_ip_info_t empty = {0};
    size_t prepared = 0;
    while (prepared < 2) {
        const network__bridge_port_t *port = &ports[prepared];
        if (port->dhcp) {
            esp_err_t error = esp_netif_dhcpc_stop(port->netif);
            if (error != ESP_OK && error != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) break;
        }
        ++prepared;
        if (esp_netif_set_ip_info(port->netif, &empty) != ESP_OK) goto failed;
    }
    if (prepared != 2 || ethernet_bridge__set(ports[0].netif, ports[1].netif) != ESP_OK) goto failed;

    memcpy(s_bridge_ports, ports, sizeof(ports));
    (void)network__route_locked(true);
    return BRUCE_OK;

failed:
    (void)ethernet__set_promiscuous(false);
    while (prepared > 0) (void)network__restore_bridge_port(&ports[--prepared]);
    (void)network__route_locked(true);
    return BRUCE_ERR_IO;
}

bruce_result_t netif__set_bridge(bool enable) {
    bruce_result_t result = network__begin_any();
    if (result != BRUCE_OK) return result;
    result = enable ? network__start_bridge_locked() : network__stop_bridge_locked();
    network__unlock();
    return result;
}

bruce_result_t netif__set_uplink(int id) {
    network__entry_t *entry = NULL;
    bruce_result_t result = id == -1 ? network__begin_any() : network__begin(id, &entry);
    if (result != BRUCE_OK) return result;
    s_pinned = id;
    (void)network__route_locked(true);
    network__unlock();
    return BRUCE_OK;
}

static esp_netif_ip_info_t network__ip_info(const netif__ipv4_t *config) {
    esp_netif_ip_info_t info = {0};
    info.ip.addr = network__net(config->ip);
    info.netmask.addr = network__net(config->netmask);
    info.gw.addr = network__net(config->gateway);
    return info;
}

static bruce_result_t network__error(esp_err_t err) {
    return err == ESP_OK ? BRUCE_OK : err == ESP_ERR_INVALID_ARG ? BRUCE_ERR_INVALID_ARGUMENT : BRUCE_ERR_IO;
}

bruce_result_t netif__set_ipv4(int id, const netif__ipv4_t *config) {
    if (config != NULL && (config->ip == 0 || config->netmask == 0)) return BRUCE_ERR_INVALID_ARGUMENT;
    network__entry_t *entry = NULL;
    bruce_result_t result = network__begin(id, &entry);
    if (result != BRUCE_OK) return result;
    esp_netif_flags_t flags = esp_netif_get_flags(entry->netif);
    esp_err_t err = ESP_OK;
    if (entry->kind == BRUCE_NETIF_CELLULAR || (flags & ESP_NETIF_FLAG_IS_PPP)) {
        result = BRUCE_ERR_UNSUPPORTED;
    } else if (flags & ESP_NETIF_DHCP_SERVER) {
        /* An access point: its server restarts on the new subnet. */
        if (config == NULL) {
            result = BRUCE_ERR_UNSUPPORTED;
        } else {
            bool serving = network__serves(entry);
            if (serving) (void)esp_netif_dhcps_stop(entry->netif);
            esp_netif_ip_info_t info = network__ip_info(config);
            err = esp_netif_set_ip_info(entry->netif, &info);
            if (serving) (void)esp_netif_dhcps_start(entry->netif);
        }
    } else if (config == NULL) {
        if (entry->dhcps != NULL) (void)esp_netif_tcpip_exec(network__dhcps_stop_in_lwip, entry);
        entry->has_dns = false;
        err = esp_netif_dhcpc_start(entry->netif);
        if (err == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) err = ESP_OK;
    } else {
        err = esp_netif_dhcpc_stop(entry->netif);
        if (err == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) err = ESP_OK;
        esp_netif_ip_info_t info = network__ip_info(config);
        if (err == ESP_OK) err = esp_netif_set_ip_info(entry->netif, &info);
        memset(entry->dns, 0, sizeof(entry->dns));
        entry->has_dns = config->dns != 0;
        entry->dns[0].ip.type = ESP_IPADDR_TYPE_V4;
        entry->dns[0].ip.u_addr.ip4.addr = network__net(config->dns);
    }
    if (result == BRUCE_OK) result = network__error(err);
    (void)network__route_locked(true);
    network__unlock();
    return result;
}

typedef struct {
    network__entry_t *entry;
    int id;
    esp_ip4_addr_t ip, netmask;
} network__dhcps_start_t;

static esp_err_t network__dhcps_start_in_lwip(void *context) {
    network__dhcps_start_t *start = context;
    struct netif *lwip = esp_netif_get_netif_impl(start->entry->netif);
    dhcps_t *dhcps = lwip != NULL ? dhcps_new() : NULL;
    if (dhcps == NULL) return ESP_ERR_NO_MEM;
    ip4_addr_t ip = {.addr = start->ip.addr}, netmask = {.addr = start->netmask.addr};
    (void)dhcps_set_new_lease_cb(dhcps, network__dhcps_lease, (void *)(intptr_t)start->id);
    (void)dhcps_set_option_info(dhcps, SUBNET_MASK, &netmask, sizeof(netmask));
    if (dhcps_start(dhcps, lwip, ip) != ERR_OK) {
        dhcps_delete(dhcps);
        return ESP_FAIL;
    }
    start->entry->dhcps = dhcps;
    return ESP_OK;
}

bruce_result_t netif__set_dhcp_server(int id, bool enable) {
    network__entry_t *entry = NULL;
    bruce_result_t result = network__begin(id, &entry);
    if (result != BRUCE_OK) return result;
    esp_netif_flags_t flags = esp_netif_get_flags(entry->netif);
    esp_netif_dhcp_status_t status = ESP_NETIF_DHCP_STOPPED;
    esp_netif_ip_info_t info;
    esp_err_t err = ESP_OK;
    if (entry->kind == BRUCE_NETIF_CELLULAR || (flags & ESP_NETIF_FLAG_IS_PPP)) {
        result = BRUCE_ERR_UNSUPPORTED;
    } else if (flags & ESP_NETIF_DHCP_SERVER) {
        /* Restarted: the DNS offer can only change while it is stopped.
         * Unset, devices would ask Bruce, which answers no DNS. */
        err = esp_netif_dhcps_stop(entry->netif);
        if (err == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) err = ESP_OK;
        if (enable && err == ESP_OK) {
            uint8_t offer = OFFER_DNS;
            (void)esp_netif_dhcps_option(
                entry->netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof(offer)
            );
            int route = network__find_locked(esp_netif_get_default_netif());
            esp_netif_dns_info_t *dns = network__client_dns_locked(route);
            if (dns != NULL) (void)esp_netif_set_dns_info(entry->netif, ESP_NETIF_DNS_MAIN, dns);
            err = esp_netif_dhcps_start(entry->netif);
        }
    } else if (!enable) {
        if (entry->dhcps != NULL) err = esp_netif_tcpip_exec(network__dhcps_stop_in_lwip, entry);
    } else if (entry->dhcps == NULL) {
        /* It answers from its own address: a fixed one. */
        bool client =
            esp_netif_dhcpc_get_status(entry->netif, &status) == ESP_OK && status == ESP_NETIF_DHCP_STARTED;
        if (client || esp_netif_get_ip_info(entry->netif, &info) != ESP_OK || info.ip.addr == 0) {
            result = BRUCE_ERR_INVALID_STATE;
        } else {
            network__dhcps_start_t start = {.entry = entry, .id = id, .ip = info.ip, .netmask = info.netmask};
            err = esp_netif_tcpip_exec(network__dhcps_start_in_lwip, &start);
            if (err == ESP_ERR_NO_MEM) result = BRUCE_ERR_NO_MEMORY;
        }
    }
    if (!enable) network__forget_leases(id);
    if (result == BRUCE_OK) result = network__error(err);
    /* Serving takes it off the route; devices get the uplink's DNS. */
    (void)network__route_locked(true);
    network__unlock();
    return result;
}

bruce_result_t netif__set_nat(int id, bool enable) {
    network__entry_t *entry = NULL;
    bruce_result_t result = network__begin(id, &entry);
    if (result != BRUCE_OK) return result;
    esp_netif_ip_info_t info;
    if (enable && !network__has_address(entry->netif, &info)) result = BRUCE_ERR_INVALID_STATE;
    else result = network__nat_locked(id, enable);
    network__unlock();
    return result;
}

bruce_result_t netif__set_forwarding(bool enable) {
    bruce_result_t result = network__begin_any();
    if (result != BRUCE_OK) return result;
    s_forwarding = enable;
    network__update_forwarding_locked();
    network__unlock();
    return BRUCE_OK;
}

int netif__leases(netif__lease_t *out, size_t capacity) {
    if (out == NULL && capacity > 0) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t result = permission__check(BRUCE_PERMISSION_NETWORK);
    if (result != BRUCE_OK) return result;
    portENTER_CRITICAL(&s_leases_mux);
    int count = s_lease_count < (int)capacity ? s_lease_count : (int)capacity;
    for (int i = 0; i < count; ++i) out[i] = s_leases[s_lease_count - count + i].lease;
    portEXIT_CRITICAL(&s_leases_mux);
    return count;
}

/* ---- Local IPv4 discovery ------------------------------------------------- */

static bool network__discoverable(bruce_netif_kind_t kind) {
    return kind == BRUCE_NETIF_WIFI_STATION || kind == BRUCE_NETIF_WIFI_AP ||
           kind == BRUCE_NETIF_ETHERNET || kind == BRUCE_NETIF_USB_ETHERNET;
}

bruce_result_t netif__discover_start(int id, netif__discovery_t *scan) {
    if (scan == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    bruce_result_t result = permission__check(BRUCE_PERMISSION_NETWORK);
    if (result != BRUCE_OK) return result;
    netif__info_t info;
    result = netif__get(id, &info);
    if (result != BRUCE_OK) return result;
    if (!network__discoverable(info.kind)) return BRUCE_ERR_UNSUPPORTED;
    if (!info.up || info.netmask == 0) return BRUCE_ERR_INVALID_STATE;

    uint32_t subnet = info.ip & info.netmask;
    uint32_t broadcast = subnet | ~info.netmask;
    uint32_t first = subnet + 1;
    uint32_t last = broadcast - 1;
    if (info.netmask < UINT32_C(0xffffff00)) {
        uint32_t block = info.ip & UINT32_C(0xffffff00);
        if (first < block) first = block;
        if (last > (block | 255u)) last = block | 255u;
    }
    if (broadcast - subnet < 3) return BRUCE_ERR_UNSUPPORTED;
    *scan = (netif__discovery_t){
        .id = id, .ip = info.ip, .netmask = info.netmask, .pending = first, .next = first, .last = last,
    };
    return BRUCE_OK;
}

typedef struct {
    esp_netif_t *netif;
    netif__discovery_t *scan;
    netif__neighbor_t *out;
    int count;
} network__discovery_poll_t;

static esp_err_t network__discover_in_lwip(void *context) {
    network__discovery_poll_t *poll = context;
    netif__discovery_t *scan = poll->scan;
    struct netif *link = esp_netif_get_netif_impl(poll->netif);
    if (link == NULL || !(link->flags & NETIF_FLAG_ETHARP) || !netif_is_up(link) || !netif_is_link_up(link) ||
        netif_ip4_addr(link)->addr != network__net(scan->ip) ||
        netif_ip4_netmask(link)->addr != network__net(scan->netmask)) return ESP_ERR_INVALID_STATE;

    for (uint32_t ip = scan->pending; ip < scan->next; ++ip) {
        if (ip == scan->ip) continue;
        ip4_addr_t address = {.addr = network__net(ip)};
        struct eth_addr *mac;
        const ip4_addr_t *cached;
        if (etharp_find_addr(link, &address, &mac, &cached) < 0) continue;
        netif__neighbor_t *neighbor = &poll->out[poll->count++];
        neighbor->ip = ip;
        memcpy(neighbor->mac, mac->addr, sizeof(neighbor->mac));
    }

    scan->pending = scan->next;
    for (unsigned i = 0; i < BRUCE_NETIF_DISCOVERY_BATCH && scan->next <= scan->last; ++i, ++scan->next) {
        if (scan->next == scan->ip) continue;
        ip4_addr_t address = {.addr = network__net(scan->next)};
        (void)etharp_request(link, &address);
    }
    /* Leave room for replies in lwIP's small ARP cache before sending again. */
    scan->ready_at_us = esp_timer_get_time() + 150000;
    return ESP_OK;
}

int netif__discover_poll(netif__discovery_t *scan, netif__neighbor_t *out, bool *complete) {
    if (scan == NULL || out == NULL || complete == NULL || scan->netmask == 0 ||
        scan->pending > scan->next || scan->next - scan->pending > BRUCE_NETIF_DISCOVERY_BATCH ||
        scan->last == UINT32_MAX) return BRUCE_ERR_INVALID_ARGUMENT;
    *complete = scan->pending > scan->last;
    if (*complete || esp_timer_get_time() < scan->ready_at_us) return 0;

    network__entry_t *entry;
    bruce_result_t result = network__begin(scan->id, &entry);
    if (result != BRUCE_OK) return result;
    network__discovery_poll_t poll = {.netif = entry->netif, .scan = scan, .out = out};
    esp_err_t err = esp_netif_tcpip_exec(network__discover_in_lwip, &poll);
    network__unlock();
    if (err != ESP_OK) return err == ESP_ERR_INVALID_STATE ? BRUCE_ERR_INVALID_STATE : BRUCE_ERR_IO;
    *complete = scan->pending > scan->last;
    return poll.count;
}


static const struct {
    const char *service;
    netif__device_type_t type;
    const char *label;
} network__device_services[] = {
    {"_ipp", BRUCE_NETIF_DEVICE_PRINTER, "IPP"},
    {"_ipps", BRUCE_NETIF_DEVICE_PRINTER, "IPPS"},
    {"_pdl-datastream", BRUCE_NETIF_DEVICE_PRINTER, "Raw printing"},
    {"_uscan", BRUCE_NETIF_DEVICE_SCANNER, "AirScan"},
    {"_uscans", BRUCE_NETIF_DEVICE_SCANNER, "Secure AirScan"},
    {"_googlecast", BRUCE_NETIF_DEVICE_MEDIA_PLAYER, "Google Cast"},
    {"_airplay", BRUCE_NETIF_DEVICE_MEDIA_PLAYER, "AirPlay"},
    {"_smb", BRUCE_NETIF_DEVICE_FILE_SERVER, "SMB"},
    /* These services can reveal an ordinary host without identifying its type. */
    {"_workstation", BRUCE_NETIF_DEVICE_UNKNOWN, "Workstation"},
    {"_companion-link", BRUCE_NETIF_DEVICE_UNKNOWN, "Companion Link"},
    {"_apple-mobdev2", BRUCE_NETIF_DEVICE_UNKNOWN, "Apple device sync"},
    {"_adb-tls-connect", BRUCE_NETIF_DEVICE_UNKNOWN, "Wireless debugging"},
    {"_http", BRUCE_NETIF_DEVICE_UNKNOWN, "HTTP"},
    {"_https", BRUCE_NETIF_DEVICE_UNKNOWN, "HTTPS"},
    {"_ftp", BRUCE_NETIF_DEVICE_UNKNOWN, "FTP"},
    {"_ssh", BRUCE_NETIF_DEVICE_UNKNOWN, "SSH"},
};

const char *netif__neighbor_service_name(unsigned index) {
    return index < sizeof(network__device_services) / sizeof(network__device_services[0])
        ? network__device_services[index].label : NULL;
}

static void network__classify_results(
    const mdns_result_t *results, esp_netif_t *link, netif__device_type_t type,
    const netif__neighbor_t *neighbors, size_t count, netif__device_type_t *types, netif__neighbor_details_t *details,
    uint32_t *services, unsigned service_index
) {
    for (const mdns_result_t *record = results; record != NULL; record = record->next) {
        if (record->esp_netif != link) continue;
        for (const mdns_ip_addr_t *address = record->addr; address != NULL; address = address->next) {
            if (address->addr.type != ESP_IPADDR_TYPE_V4) continue;
            uint32_t ip = network__host(address->addr.u_addr.ip4.addr);
            for (size_t i = 0; i < count; ++i) {
                if (neighbors[i].ip != ip) continue;
                if (services) services[i] |= UINT32_C(1) << service_index;
                netif__device_type_t *type_out = types != NULL ? &types[i] : &details[i].type;
                if (*type_out == BRUCE_NETIF_DEVICE_UNKNOWN) *type_out = type;
                if (details != NULL && details[i].hostname[0] == '\0' && record->hostname != NULL &&
                    strspn(record->hostname, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.") ==
                        strlen(record->hostname)) {
                    strlcpy(details[i].hostname, record->hostname, sizeof(details[i].hostname));
                }
            }
        }
    }
}

static bruce_result_t network__mdns_begin(int id, esp_netif_t **out_link, bool *initialized) {
    network__entry_t *entry;
    bruce_result_t result = network__begin(id, &entry);
    if (result != BRUCE_OK) return result;
    esp_netif_ip_info_t info;
    if (s_classifying) result = BRUCE_ERR_BUSY;
    else if (!network__discoverable(entry->kind) || !network__has_address(entry->netif, &info))
        result = BRUCE_ERR_INVALID_STATE;
    if (result != BRUCE_OK) {
        network__unlock();
        return result;
    }
    s_classifying = true;
    esp_netif_t *link = entry->netif;
    *out_link = link;
    esp_err_t err = mdns_init();
    *initialized = err == ESP_OK;
    if (*initialized) err = mdns_register_netif(link);
    if (err == ESP_OK) {
        s_classify_netif = link;
        err = mdns_netif_action(link, MDNS_EVENT_ENABLE_IP4);
    }
    network__unlock();

    return err == ESP_OK ? BRUCE_OK : BRUCE_ERR_IO;
}

static void network__mdns_end(bool initialized) {
    network__lock();
    if (s_classify_netif != NULL) {
        (void)mdns_unregister_netif(s_classify_netif);
        s_classify_netif = NULL;
    }
    network__unlock();
    if (initialized) mdns_free();
    network__lock();
    s_classifying = false;
    network__unlock();
}
static bruce_result_t network__describe_neighbors(
    int id, const netif__neighbor_t *neighbors, size_t count, netif__device_type_t *types,
    netif__neighbor_details_t *details, uint32_t *services
) {
    esp_netif_t *link = NULL;
    bool initialized = false;
    bruce_result_t result = network__mdns_begin(id, &link, &initialized);
    if (!link) return result;
    if (result == BRUCE_OK) {
        enum { QUERY_MS = 850, WAIT_MS = 1500 };
        mdns_search_once_t *queries[sizeof(network__device_services) / sizeof(network__device_services[0])];
        size_t service_count = sizeof(queries) / sizeof(queries[0]);
        int64_t deadline = esp_timer_get_time() + WAIT_MS * 1000;
        for (size_t i = 0; i < service_count; ++i) {
            queries[i] = NULL;
            if (details == NULL && network__device_services[i].type == BRUCE_NETIF_DEVICE_UNKNOWN) continue;
            queries[i] = mdns_query_async_new(
                NULL, network__device_services[i].service, "_tcp", MDNS_TYPE_PTR, QUERY_MS, 24, NULL
            );
        }
        for (size_t i = 0; i < service_count; ++i) {
            if (queries[i] == NULL) continue;
            int64_t remaining_us = deadline - esp_timer_get_time();
            uint32_t remaining_ms = remaining_us > 0 ? (uint32_t)(remaining_us / 1000) : 0;
            mdns_result_t *records = NULL;
            if (!mdns_query_async_get_results(queries[i], remaining_ms, &records, NULL)) continue;
            network__lock();
            if (s_classify_netif == link)
                network__classify_results(
                    records, link, network__device_services[i].type, neighbors, count, types, details, services, i
                );
            network__unlock();
            mdns_query_results_free(records);
            (void)mdns_query_async_delete(queries[i]);
        }
    }

    network__mdns_end(initialized);
    return result;
}

int netif__browse_services(int id, const char *service, const char *txt_key,
                          netif__service_t *out, size_t capacity) {
    if (!service || !out || capacity == 0 || capacity > 24) return BRUCE_ERR_INVALID_ARGUMENT;
    esp_netif_t *link = NULL;
    bool initialized = false;
    bruce_result_t result = network__mdns_begin(id, &link, &initialized);
    if (!link) return result;

    mdns_result_t *records = NULL;
    if (result == BRUCE_OK && mdns_query_ptr(service, "_tcp", 1000, capacity, &records) != ESP_OK)
        result = BRUCE_ERR_IO;

    size_t count = 0;
    for (const mdns_result_t *record = records; record && count < capacity; record = record->next) {
        if (record->esp_netif != link || !record->hostname || !record->port) continue;
        netif__service_t row = {.port = record->port};
        if (strlcpy(row.hostname, record->hostname, sizeof(row.hostname)) >= sizeof(row.hostname))
            continue;
        strlcpy(row.name, record->instance_name ? record->instance_name : record->hostname, sizeof(row.name));
        for (const mdns_ip_addr_t *address = record->addr; address; address = address->next) {
            if (address->addr.type != ESP_IPADDR_TYPE_V4) continue;
            row.ip = network__host(address->addr.u_addr.ip4.addr);
            break;
        }
        for (size_t i = 0; txt_key && i < record->txt_count; ++i) {
            if (strcmp(record->txt[i].key, txt_key) != 0 || !record->txt[i].value) continue;
            size_t length = record->txt_value_len[i];
            if (length < sizeof(row.txt) && !memchr(record->txt[i].value, 0, length))
                memcpy(row.txt, record->txt[i].value, length);
            break;
        }
        out[count++] = row;
    }
    mdns_query_results_free(records);
    network__mdns_end(initialized);
    return result == BRUCE_OK ? (int)count : result;
}

bruce_result_t netif__classify_neighbors(
    int id, const netif__neighbor_t *neighbors, size_t count, netif__device_type_t *types
) {
    if (count == 0) return BRUCE_OK;
    if (neighbors == NULL || types == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    for (size_t i = 0; i < count; ++i) types[i] = BRUCE_NETIF_DEVICE_UNKNOWN;
    return network__describe_neighbors(id, neighbors, count, types, NULL, NULL);
}

static bruce_result_t network__lookup_neighbors(
    int id, const netif__neighbor_t *neighbors, size_t count, netif__neighbor_details_t *details, uint32_t *services,
    bool discover_services
) {
    if (count == 0) return BRUCE_OK;
    if (neighbors == NULL || details == NULL || count > 256) return BRUCE_ERR_INVALID_ARGUMENT;
    memset(details, 0, count * sizeof(*details));
    if (services) memset(services, 0, count * sizeof(*services));

    network__entry_t *entry;
    bruce_result_t result = network__begin(id, &entry);
    if (result != BRUCE_OK) return result;
    netif__info_t info;
    network__info_locked(id, &info);
    char interface[8];
    bool has_name = esp_netif_get_netif_impl_name(entry->netif, interface) == ESP_OK;
    network__unlock();
    if (!info.up || !network__discoverable(info.kind)) return BRUCE_ERR_INVALID_STATE;

    portENTER_CRITICAL(&s_leases_mux);
    for (int i = 0; i < s_lease_count; ++i) {
        const network__lease_t *entry = &s_leases[i];
        if (entry->lease.netif != id || entry->hostname[0] == '\0') continue;
        for (size_t j = 0; j < count; ++j) {
            if (entry->lease.ip == neighbors[j].ip && memcmp(entry->lease.mac, neighbors[j].mac, 6) == 0)
                memcpy(details[j].hostname, entry->hostname, sizeof(details[j].hostname));
        }
    }
    portEXIT_CRITICAL(&s_leases_mux);

    uint32_t timeout_ms = discover_services ? 750 : 30;
    if (has_name && info.netmask != 0) {
        /* Lease names may be served by the router even if DHCP advertises
         * another resolver. Keep reverse lookups on the selected link. */
        const uint32_t servers[] = {info.dns, info.gateway};
        for (size_t i = 0; i < sizeof(servers) / sizeof(servers[0]); ++i) {
            uint32_t server = servers[i];
            if (server == 0 || server == info.ip || (server & info.netmask) != (info.ip & info.netmask) ||
                (i > 0 && server == servers[0])) continue;
            neighbor_dns__lookup(interface, info.ip, server, neighbors, count, details, timeout_ms);
        }
    }

    if (discover_services) result = network__describe_neighbors(id, neighbors, count, NULL, details, services);
    if (has_name) neighbor_dns__lookup(interface, info.ip, 0, neighbors, count, details, timeout_ms);
    return result;
}


bruce_result_t netif__lookup_neighbor_names(
    int id, const netif__neighbor_t *neighbors, size_t count, netif__neighbor_details_t *details
) {
    if (count > BRUCE_NETIF_DISCOVERY_BATCH) return BRUCE_ERR_INVALID_ARGUMENT;
    return network__lookup_neighbors(id, neighbors, count, details, NULL, false);
}

bruce_result_t netif__describe_neighbor_services(
    int id, const netif__neighbor_t *neighbors, size_t count, netif__neighbor_details_t *details, uint32_t *services
) {
    return network__lookup_neighbors(id, neighbors, count, details, services, true);
}

bruce_result_t netif__describe_neighbors(
    int id, const netif__neighbor_t *neighbors, size_t count, netif__neighbor_details_t *details
) {
    return netif__describe_neighbor_services(id, neighbors, count, details, NULL);
}
