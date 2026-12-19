#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_netif.h"

/* Configure the transparent two-port relay on lwIP's thread. */
esp_err_t ethernet_bridge__set(esp_netif_t *first, esp_netif_t *second);
/* Clear the lwIP default if it still points at either bridge port. */
void ethernet_bridge__clear_default(void);
/* Takes ownership of a heap-allocated frame, like the Ethernet netif input. */
esp_err_t ethernet_bridge__receive(esp_netif_t *source, void *frame, size_t length);
