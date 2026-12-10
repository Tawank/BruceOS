#pragma once

#include <stddef.h>
#include <stdint.h>

/* Finding JPEG pictures in a byte stream: one snapshot, or the frames of an
 * MJPEG stream (multipart/x-mixed-replace), whatever separates them. */

/* Offset of the next start of a JPEG (FF D8 FF) at or after `from`, or -1. */
long mjpeg__find_start(const uint8_t *data, size_t length, size_t from);

/* Length of the JPEG that starts at `data`: 0 while it is still incomplete,
 * -1 when it is not a valid one. Walks the markers, so an EXIF thumbnail's
 * end inside it doesn't end it early. */
long mjpeg__length(const uint8_t *data, size_t length);
