#pragma once

#include <stdbool.h>

#include "esp_netif.h"

/* Starts the board's onboard Ethernet interface, if present. */
void ethernet__start(void);
bool ethernet__link_info(esp_netif_t *netif, unsigned *speed_mbps, bool *full_duplex);
bool ethernet__bridge_available(void);
bool ethernet__set_promiscuous(bool enabled);
