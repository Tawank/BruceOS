#pragma once

#include "esp_heap_caps.h"

/* wolfSSH's session, channel and packet storage can use byte-addressable
 * PSRAM. Leave wolfCrypt and FreeRTOS on their own allocation paths. */
#define WMALLOC_USER
#define WMALLOC(size, heap, type) \
    ((void)(heap), (void)(type), heap_caps_malloc_prefer((size), 2, \
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))
#define WFREE(ptr, heap, type) \
    ((void)(heap), (void)(type), heap_caps_free(ptr))
#define WREALLOC(ptr, size, heap, type) \
    ((void)(heap), (void)(type), heap_caps_realloc_prefer((ptr), (size), 2, \
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))
