#pragma once

#include "core_sdk/result.h"
#include "esp_netif.h"

#define NETWORK__USB_ETHERNET_KEY "USB_ETH"

/* Initializes the transport-neutral ESP-NETIF/lwIP runtime and the default
 * event loop, without starting Wi-Fi or requiring a radio permission. */
bruce_result_t network__init(void);

/* Registers the persistent USB Ethernet netif after it is created. */
void network__register_usb_ethernet(esp_netif_t *netif);

/* The USB Ethernet interface while it is up and has an IPv4 address. */
esp_netif_t *network__usb_ethernet_online(void);
