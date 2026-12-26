#include "neighbor_dns.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/sockets.h"

#define DNS_HEADER_SIZE 12
#define DNS_PTR 12
#define DNS_IN 1
#define DNS_QUERY_SIZE 48
#define DNS_REPLY_SIZE 512
#define MDNS_GROUP 0xe00000fbu
#define MDNS_PORT 5353

static uint16_t neighbor_dns__u16(const uint8_t *bytes) {
    return ((uint16_t)bytes[0] << 8) | bytes[1];
}

static void neighbor_dns__ptr_name(uint32_t ip, char name[32]) {
    snprintf(name, 32, "%u.%u.%u.%u.in-addr.arpa",
             (unsigned)(ip & 255), (unsigned)((ip >> 8) & 255),
             (unsigned)((ip >> 16) & 255), (unsigned)(ip >> 24));
}

static size_t neighbor_dns__query(uint8_t packet[DNS_QUERY_SIZE], uint16_t id, uint32_t ip, bool multicast) {
    char name[32];
    neighbor_dns__ptr_name(ip, name);
    memset(packet, 0, DNS_HEADER_SIZE);
    packet[0] = id >> 8;
    packet[1] = id;
    packet[2] = multicast ? 0 : 1; /* A conventional recursive query for the on-link DNS server. */
    packet[5] = 1;
    size_t cursor = DNS_HEADER_SIZE;
    const char *label = name;
    while (*label != '\0') {
        const char *dot = strchr(label, '.');
        size_t length = dot ? (size_t)(dot - label) : strlen(label);
        packet[cursor++] = (uint8_t)length;
        memcpy(packet + cursor, label, length);
        cursor += length;
        if (!dot) break;
        label = dot + 1;
    }
    packet[cursor++] = 0;
    packet[cursor++] = 0;
    packet[cursor++] = DNS_PTR;
    packet[cursor++] = 0;
    packet[cursor++] = DNS_IN;
    return cursor;
}

/* Return the number of wire bytes consumed at offset. Compression pointers
 * must reference an earlier offset, and the decoded name must fit out. */
static size_t neighbor_dns__name(
    const uint8_t *packet, size_t size, size_t offset, char *out, size_t capacity
) {
    size_t pos = offset, used = 0, end = 0;
    for (unsigned steps = 0; steps < 128 && pos < size; ++steps) {
        size_t length = packet[pos++];
        if ((length & 0xc0) == 0xc0) {
            if (pos >= size) return 0;
            size_t target = ((length & 0x3f) << 8) | packet[pos++];
            if (target >= pos - 2) return 0;
            if (end == 0) end = pos;
            pos = target;
            continue;
        }
        if (length == 0) {
            out[used] = '\0';
            return (end ? end : pos) - offset;
        }
        if (length > 63 || length > size - pos || used + length + (used != 0) >= capacity) return 0;
        if (used != 0) out[used++] = '.';
        for (size_t i = 0; i < length; ++i) {
            unsigned char c = packet[pos++];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_')) return 0;
            out[used++] = (char)c;
        }
    }
    return 0;
}

static void neighbor_dns__answer(
    const uint8_t *packet, size_t size, uint16_t first_id, const netif__neighbor_t *neighbors,
    size_t count, netif__neighbor_details_t *details, bool multicast
) {
    if (size < DNS_HEADER_SIZE || (neighbor_dns__u16(packet + 2) & 0xfa0f) != 0x8000) return;
    unsigned questions = neighbor_dns__u16(packet + 4);
    if (questions != 1 && !(multicast && questions == 0)) return;
    size_t i = (uint16_t)(neighbor_dns__u16(packet) - first_id);
    if (i >= count || details[i].hostname[0] != '\0') return;
    char expected[32], name[256];
    neighbor_dns__ptr_name(neighbors[i].ip, expected);
    size_t pos = DNS_HEADER_SIZE;
    uint16_t class_mask = multicast ? 0x7fff : 0xffff;
    if (questions == 1) {
        size_t field = neighbor_dns__name(packet, size, pos, name, sizeof(name));
        pos += field;
        if (field == 0 || size - pos < 4 || strcasecmp(name, expected) != 0 ||
            neighbor_dns__u16(packet + pos) != DNS_PTR ||
            (neighbor_dns__u16(packet + pos + 2) & class_mask) != DNS_IN) return;
        pos += 4;
    }

    unsigned answers = neighbor_dns__u16(packet + 6);
    while (answers-- > 0) {
        size_t field = neighbor_dns__name(packet, size, pos, name, sizeof(name));
        if (field == 0 || size - pos - field < 10) return;
        pos += field;
        bool match = strcasecmp(name, expected) == 0 && neighbor_dns__u16(packet + pos) == DNS_PTR &&
                     (neighbor_dns__u16(packet + pos + 2) & class_mask) == DNS_IN;
        size_t length = neighbor_dns__u16(packet + pos + 8);
        pos += 10;
        if (length > size - pos) return;
        if (match && length > 0 && neighbor_dns__name(packet, size, pos, name, sizeof(name)) == length && name[0] != '\0') {
            strlcpy(details[i].hostname, name, sizeof(details[i].hostname));
            return;
        }
        pos += length;
    }
}

typedef struct {
    unsigned replies;
    unsigned nxdomain;
    unsigned empty;
    unsigned with_answers;
    unsigned other;
} neighbor_dns__replies_t;

static void neighbor_dns__drain(
    int fd, uint16_t first_id, const netif__neighbor_t *neighbors, size_t count,
    netif__neighbor_details_t *details, bool multicast, neighbor_dns__replies_t *stats
) {
    uint8_t packet[DNS_REPLY_SIZE];
    for (unsigned i = 0; i < 16; ++i) {
        struct sockaddr_in sender = {0};
        socklen_t sender_size = sizeof(sender);
        ssize_t size = recvfrom(fd, packet, sizeof(packet), MSG_DONTWAIT, (struct sockaddr *)&sender, &sender_size);
        if (size <= 0) break;
        if (size < DNS_HEADER_SIZE) continue;
        size_t index = (uint16_t)(neighbor_dns__u16(packet) - first_id);
        if (index >= count) continue;
        if (multicast && (sender.sin_port != htons(MDNS_PORT) ||
                          ntohl(sender.sin_addr.s_addr) != neighbors[index].ip)) continue;
        unsigned flags = neighbor_dns__u16(packet + 2);
        if (!(flags & 0x8000)) continue;
        ++stats->replies;
        unsigned rcode = flags & 0x0f;
        if (rcode == 3) ++stats->nxdomain;
        else if (rcode != 0) ++stats->other;
        else if (neighbor_dns__u16(packet + 6) != 0) ++stats->with_answers;
        else ++stats->empty;
        neighbor_dns__answer(packet, (size_t)size, first_id, neighbors, count, details, multicast);
    }
}

void neighbor_dns__lookup(
    const char *interface, uint32_t source, uint32_t server,
    const netif__neighbor_t *neighbors, size_t count, netif__neighbor_details_t *details, uint32_t timeout_ms
) {
    bool report = timeout_ms >= 750;
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        if (report) ESP_LOGW("neighbor_dns", "Could not open UDP socket on %s (errno %d)", interface, errno);
        return;
    }
    struct ifreq link = {0};
    strlcpy(link.ifr_name, interface, sizeof(link.ifr_name));
    const struct sockaddr_in local = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(source)};
    bool multicast = server == 0;
    const struct sockaddr_in remote = {
        .sin_family = AF_INET,
        .sin_port = htons(multicast ? MDNS_PORT : 53),
        .sin_addr.s_addr = htonl(multicast ? MDNS_GROUP : server),
    };
    if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, &link, sizeof(link)) != 0 ||
        bind(fd, (const struct sockaddr *)&local, sizeof(local)) != 0) {
        if (report) ESP_LOGW("neighbor_dns", "Could not bind DNS socket on %s (errno %d)", interface, errno);
        close(fd);
        return;
    }

    if (multicast) {
        /* An ephemeral source port requests a legacy unicast mDNS response. */
        const unsigned char ttl = 255;
        if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &local.sin_addr, sizeof(local.sin_addr)) != 0 ||
            setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl)) != 0) {
            if (report) ESP_LOGW("neighbor_dns", "Could not configure multicast on %s (errno %d)", interface, errno);
            close(fd);
            return;
        }
    } else if (connect(fd, (const struct sockaddr *)&remote, sizeof(remote)) != 0) {
        if (report) ESP_LOGW("neighbor_dns", "Could not reach DNS server via %s (errno %d)", interface, errno);
        close(fd);
        return;
    }

    uint16_t first_id = (uint16_t)esp_random();
    unsigned sent = 0;
    neighbor_dns__replies_t stats = {0};
    unsigned unresolved = 0;
    for (size_t i = 0; i < count; ++i) {
        if (details[i].hostname[0] != '\0') continue;
        ++unresolved;
        uint8_t packet[DNS_QUERY_SIZE];
        size_t size = neighbor_dns__query(packet, (uint16_t)(first_id + i), neighbors[i].ip, multicast);
        ssize_t written = multicast
                              ? sendto(fd, packet, size, MSG_DONTWAIT, (const struct sockaddr *)&remote, sizeof(remote))
                              : send(fd, packet, size, MSG_DONTWAIT);
        if (written == (ssize_t)size) ++sent;
        neighbor_dns__drain(fd, first_id, neighbors, count, details, multicast, &stats);
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (sent) {
        int64_t remaining = deadline - esp_timer_get_time();
        if (remaining <= 0) break;
        struct timeval timeout = {.tv_usec = remaining};
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(fd, &readable);
        if (select(fd + 1, &readable, NULL, NULL, &timeout) <= 0) break;
        neighbor_dns__drain(fd, first_id, neighbors, count, details, multicast, &stats);
    }
    close(fd);
    if (report && unresolved) {
        unsigned missing = 0;
        for (size_t i = 0; i < count; ++i) {
            if (!details[i].hostname[0]) ++missing;
        }
        if (missing == unresolved) {
            char address[16];
            inet_ntoa_r(remote.sin_addr, address, sizeof(address));
            ESP_LOGW("neighbor_dns", "%s via %s to %s: %u/%u sent, %u replies (%u NXDOMAIN, %u empty, %u with answers, %u other), no names",
                     multicast ? "mDNS PTR" : "DNS PTR", interface, address, sent, unresolved, stats.replies,
                     stats.nxdomain, stats.empty, stats.with_answers, stats.other);
        }
    }
}
