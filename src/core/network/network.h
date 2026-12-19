#pragma once

#include <stdbool.h>

#include "core_sdk/netif.h"
#include "core_sdk/result.h"
#include "esp_netif.h"

#define NETWORK__USB_ETHERNET_KEY "USB_ETH"

/* Initializes the transport-neutral ESP-NETIF/lwIP runtime and the default
 * event loop, without starting Wi-Fi or requiring a radio permission. */
bruce_result_t network__init(void);

/* Adds a transport's netif to the interfaces core_sdk/netif.h shows, and lets
 * it carry the default route. `online`, optional, says whether the link is
 * really usable beyond having an address (a Wi-Fi station keeps its address
 * for a while after losing the access point). Returns its id, or a negative
 * Core error. Registering the same netif again returns its id. */
int network__register(esp_netif_t *netif, bruce_netif_kind_t kind, const char *name, bool (*online)(void));

/* Before destroying a registered netif: stops its DHCP server and NAT. */
/* Drop sharing and leases when Wi-Fi stops its AP but keeps the netif. */
void network__wifi_ap_stopped(esp_netif_t *netif);
void network__unregister(esp_netif_t *netif);

/* Points the default route at the best interface that is online and returns
 * it, or NULL when none is. Cheap when nothing changed. */
esp_netif_t *network__update_route(void);

/* Whether an Ethernet interface can carry internet traffic. With uplink_only,
 * it must also be the active default route. */
bool network__ethernet_online(bool uplink_only);

/* USB host reports its adapter's promiscuous filter support and clears it
 * before stopping the USB Ethernet netif. */
void network__bridge_usb_ready(bool ready);
