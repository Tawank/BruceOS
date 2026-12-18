#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "core_sdk/result.h"
#include "geo.h"

typedef struct {
    geo_point_t *points; /* At GEO_MAX_ZOOM. */
    size_t count;
    bool truncated;
} markers_t;

/* Load a Bruce WiGLE CSV or GPS Tracker GPX. Replace the markers on success. */
bruce_result_t markers__load(markers_t *markers, const char *path);
void markers__free(markers_t *markers);
