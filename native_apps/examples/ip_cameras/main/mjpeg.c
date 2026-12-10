#include "mjpeg.h"

#include <string.h>

#define MJPEG_SOI 0xD8
#define MJPEG_EOI 0xD9
#define MJPEG_SOS 0xDA

long mjpeg__find_start(const uint8_t *data, size_t length, size_t from) {
    while (from + 3 <= length) {
        const uint8_t *mark = memchr(data + from, 0xFF, length - from - 2);
        if (mark == NULL) return -1;
        size_t at = (size_t)(mark - data);
        if (mark[1] == MJPEG_SOI && mark[2] == 0xFF) return (long)at;
        from = at + 1;
    }
    return -1;
}

static int mjpeg__is_restart(uint8_t marker) { return marker >= 0xD0 && marker <= 0xD7; }

long mjpeg__length(const uint8_t *data, size_t length) {
    if (length < 2) return 0;
    if (data[0] != 0xFF || data[1] != MJPEG_SOI) return -1;
    size_t at = 2;
    for (;;) {
        if (at + 2 > length) return 0;
        if (data[at] != 0xFF) return -1;
        uint8_t marker = data[at + 1];
        if (marker == 0xFF) { /* Fill byte before a marker. */
            at++;
            continue;
        }
        if (marker == MJPEG_EOI) return (long)(at + 2);
        if (marker == 0x01 || mjpeg__is_restart(marker)) {
            at += 2;
            continue;
        }
        if (at + 4 > length) return 0;
        size_t segment = (size_t)data[at + 2] << 8 | data[at + 3];
        if (segment < 2) return -1;
        at += 2 + segment;
        if (marker != MJPEG_SOS) continue;
        /* Entropy-coded data: an FF in it is followed by 00 (a stuffed FF)
         * or a restart marker; anything else is the next marker. A
         * progressive JPEG has several scans, so the walk goes on. */
        for (;;) {
            const uint8_t *mark = at < length ? memchr(data + at, 0xFF, length - at) : NULL;
            if (mark == NULL) return 0;
            at = (size_t)(mark - data);
            if (at + 2 > length) return 0;
            uint8_t next = data[at + 1];
            if (next == 0x00 || mjpeg__is_restart(next)) at += 2;
            else if (next == 0xFF) at++;
            else break;
        }
    }
}
