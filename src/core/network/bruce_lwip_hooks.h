#pragma once

/* Bruce's lwIP hooks, added to ESP-IDF's through ESP_IDF_LWIP_HOOK_FILENAME
 * (src/CMakeLists.txt). Included from lwipopts.h, before lwIP's own types:
 * keep it to plain C types. */

#include <stdint.h>

struct pbuf;

/* lwIP forwards between interfaces (CONFIG_LWIP_IP_FORWARD) only while NAT or
 * forwarding is on (core/network/network.c): 0 refuses, -1 lets lwIP decide. */
int network__ip4_canforward(struct pbuf *packet, uint32_t destination);
#define LWIP_HOOK_IP4_CANFORWARD(packet, destination) network__ip4_canforward((packet), (destination))
