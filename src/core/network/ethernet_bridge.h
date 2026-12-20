#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "core_sdk/netif.h"
#include "esp_netif.h"

/* Configure the transparent two-port relay on lwIP's thread. */
esp_err_t ethernet_bridge__set(esp_netif_t *first, esp_netif_t *second);
/* Clear the lwIP default if it still points at either bridge port. */
void ethernet_bridge__clear_default(void);
bruce_result_t ethernet_bridge__vlan_counters(bruce_netif_kind_t kind, netif__vlan_counters_t *out);
/* Counts and takes ownership of a received Ethernet frame. */
esp_err_t ethernet_bridge__receive(esp_netif_t *source, bruce_netif_kind_t kind, void *frame, size_t length);
