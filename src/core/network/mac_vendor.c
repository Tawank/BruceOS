#include "core_sdk/netif.h"

#include <string.h>

extern const uint8_t mac_vendors_start[] asm("_binary_mac_vendors_bin_start");

static uint16_t mac_vendor__u16(const uint8_t *bytes) {
    return ((uint16_t)bytes[0] << 8) | bytes[1];
}

const char *netif__mac_vendor(const uint8_t mac[6]) {
    /* Locally administered and multicast addresses have no reliable vendor. */
    if (mac == NULL || (mac[0] & 3u) != 0) return NULL;
    const uint8_t *rows = mac_vendors_start + 2;
    size_t count = mac_vendor__u16(mac_vendors_start);
    size_t first = 0, end = count;
    while (first < end) {
        size_t mid = first + (end - first) / 2;
        const uint8_t *row = rows + mid * 4;
        int order = memcmp(mac, row, 3);
        if (order < 0) end = mid;
        else if (order > 0) first = mid + 1;
        else {
            const uint8_t *names = rows + count * 4;
            return (const char *)(names + mac_vendor__u16(names + row[3] * 2));
        }
    }
    return NULL;
}
