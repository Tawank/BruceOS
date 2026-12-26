#pragma once

#include "core_sdk/netif.h"

/* server 0 sends a link-local mDNS query. */
void neighbor_dns__lookup(
    const char *interface, uint32_t source, uint32_t server,
    const netif__neighbor_t *neighbors, size_t count, netif__neighbor_details_t *details, uint32_t timeout_ms
);
