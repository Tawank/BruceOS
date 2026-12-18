#include "markers.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "core_sdk/memory.h"
#include "core_sdk/storage.h"

#define MARKERS_MAX 4096

typedef struct {
    int latitude;
    int longitude;
} csv_columns_t;

static bool markers__number(const char *text, char terminator, double limit, double *out) {
    char *end;
    double value = strtod(text, &end);
    if (end == text) return false;
    while (isspace((unsigned char)*end)) ++end;
    if (*end != terminator || !isfinite(value) || fabs(value) > limit) return false;
    *out = value;
    return true;
}

/* Split in place, keeping commas inside quoted SSIDs in the same field. */
static char *markers__field(char **next) {
    char *field = *next;
    bool quoted = false;
    char *end = field;
    for (; *end != '\0'; ++end) {
        if (*end == '"') quoted = !quoted;
        if (*end == ',' && !quoted) break;
    }
    *next = *end == ',' ? end + 1 : NULL;
    *end = '\0';
    if (end - field >= 2 && *field == '"' && end[-1] == '"') {
        end[-1] = '\0';
        ++field;
    }
    return field;
}

static bool markers__csv(char *line, csv_columns_t *columns, double *lat, double *lon) {
    bool have_lat = false, have_lon = false;
    bool header = columns->latitude < 0 || columns->longitude < 0;
    csv_columns_t found = {-1, -1};
    for (int i = 0; line != NULL; ++i) {
        const char *field = markers__field(&line);
        if (header) {
            if (strcasecmp(field, "CurrentLatitude") == 0) found.latitude = i;
            if (strcasecmp(field, "CurrentLongitude") == 0) found.longitude = i;
        } else {
            if (i == columns->latitude) have_lat = markers__number(field, '\0', 90, lat);
            if (i == columns->longitude) have_lon = markers__number(field, '\0', 180, lon);
            if (i >= columns->latitude && i >= columns->longitude) break;
        }
    }
    if (header && found.latitude >= 0 && found.longitude >= 0) *columns = found;
    return have_lat && have_lon;
}

/* Original Bruce writes one opening track-point tag per line. */
static bool markers__gpx(char *line, double *lat, double *lon) {
    char *tag = strstr(line, "<trkpt ");
    if (tag == NULL) return false;
    char *end = strchr(tag, '>');
    if (end == NULL) return false;
    *end = '\0';
    const char *latitude = strstr(tag, " lat=\"");
    const char *longitude = strstr(tag, " lon=\"");
    return latitude != NULL && longitude != NULL && markers__number(latitude + 6, '"', 90, lat) &&
           markers__number(longitude + 6, '"', 180, lon);
}

void markers__free(markers_t *markers) {
    memory__free(markers->points);
    *markers = (markers_t){0};
}

bruce_result_t markers__load(markers_t *markers, const char *path) {
    bruce_file_id_t file;
    bruce_result_t result = storage__open(path, BRUCE_STORAGE_OPEN_READ, &file);
    if (result != BRUCE_OK) return result;

    const char *extension = strrchr(path, '.');
    bool gpx = extension != NULL && strcasecmp(extension, ".gpx") == 0;
    csv_columns_t columns = {-1, -1};
    markers_t loaded = {0};
    size_t capacity = 0;
    char block[512], line[1024];
    size_t length = 0;
    while (result == BRUCE_OK && !loaded.truncated) {
        size_t bytes;
        result = storage__read(file, block, sizeof(block), &bytes);
        if (result != BRUCE_OK) break;
        for (size_t i = 0; i < bytes || bytes == 0; ++i) {
            char c = bytes == 0 ? '\n' : block[i];
            if (c != '\n') {
                if (length < sizeof(line)) line[length++] = c;
                continue;
            }

            size_t end = length;
            length = 0;
            if (end < sizeof(line)) {
                if (end > 0 && line[end - 1] == '\r') --end;
                line[end] = '\0';
                double lat, lon;
                if (gpx ? markers__gpx(line, &lat, &lon) : markers__csv(line, &columns, &lat, &lon)) {
                    if (loaded.count == MARKERS_MAX) {
                        loaded.truncated = true;
                        break;
                    }
                    if (loaded.count == capacity) {
                        capacity = capacity == 0 ? 64 : capacity * 2;
                        geo_point_t *points = memory__realloc(loaded.points, capacity * sizeof(*points));
                        if (points == NULL) {
                            result = BRUCE_ERR_NO_MEMORY;
                            break;
                        }
                        loaded.points = points;
                    }
                    loaded.points[loaded.count++] = geo__from_lat_lon(lat, lon, GEO_MAX_ZOOM);
                }
            }
            if (bytes == 0) break;
        }
        if (bytes == 0) break;
    }

    storage__close(file);
    if (result == BRUCE_OK && loaded.count == 0) result = BRUCE_ERR_NOT_FOUND;
    if (result == BRUCE_OK) {
        markers__free(markers);
        *markers = loaded;
    } else {
        markers__free(&loaded);
    }
    return result;
}
