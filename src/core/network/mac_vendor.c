#include "core_sdk/netif.h"

#include <string.h>

extern const uint8_t mac_vendors_start[] asm("_binary_mac_vendors_bin_start");

static uint16_t mac_vendor__u16(const uint8_t *bytes) {
    return ((uint16_t)bytes[0] << 8) | bytes[1];
}

const char *netif__mac_vendor(const uint8_t mac[6]) {
    /* Locally administered and multicast addresses have no reliable vendor. */
    if (mac == NULL || (mac[0] & 3u) != 0) return NULL;
    enum { BUCKET_COUNT = 64, ROW_SIZE = 3 };
    const uint8_t *starts = mac_vendors_start;
    const uint8_t *rows = starts + (BUCKET_COUNT + 1) * 2;
    size_t bucket = mac[0] >> 2;
    size_t first = mac_vendor__u16(starts + bucket * 2);
    size_t end = mac_vendor__u16(starts + (bucket + 1) * 2);
    while (first < end) {
        size_t mid = first + (end - first) / 2;
        const uint8_t *row = rows + mid * ROW_SIZE;
        int order = memcmp(mac + 1, row, 2);
        if (order < 0) end = mid;
        else if (order > 0) first = mid + 1;
        else {
            size_t count = mac_vendor__u16(starts + BUCKET_COUNT * 2);
            const uint8_t *names = rows + count * ROW_SIZE;
            return (const char *)(names + mac_vendor__u16(names + row[2] * 2));
        }
    }
    return NULL;
}
