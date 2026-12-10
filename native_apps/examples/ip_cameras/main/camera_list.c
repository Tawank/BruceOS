#include "camera_list.h"

#include <stdio.h>
#include <string.h>

#include "bruce_sdk.h"

#define CAMERA_FILE "cameras.txt"
#define CAMERA_FILE_MAX 12288u

typedef struct {
    const char *name;
    const char *place;
    const char *url;
} camera_builtin_t;

/* Webcams their owners publish for everyone, as one JPEG that they renew
 * every few minutes. Plain HTTP where the site offers it, which saves the
 * TLS handshake. */
static const camera_builtin_t s_builtin[] = {
    {"Zugspitze", "Alps", "http://www.foto-webcam.eu/webcam/zugspitze/current/400.jpg"},
    {"Eibsee", "Alps", "http://www.foto-webcam.eu/webcam/eibsee-hotel/current/400.jpg"},
    {"Drei Zinnen", "Dolomites", "http://www.foto-webcam.eu/webcam/dreizinnenblick/current/400.jpg"},
    {"Bardolino, Lake Garda", "Italy", "http://www.foto-webcam.eu/webcam/bardolino/current/400.jpg"},
    {"Flensburg", "Germany", "http://www.foto-webcam.eu/webcam/flensburg/current/400.jpg"},
    {"Morskie Oko - Rysy", "Tatras", "http://pogoda.topr.pl/download/current/mors.jpeg"},
    {"Morskie Oko - Mnich", "Tatras", "http://pogoda.topr.pl/download/current/momn.jpeg"},
    {"Kasprowy Wierch - Swinica", "Tatras", "http://pogoda.topr.pl/download/current/kwgs.jpeg"},
    {"Kasprowy - Czerwone Wierchy", "Tatras", "http://pogoda.topr.pl/download/current/kwgr.jpeg"},
    {"Hala Gasienicowa - Granaty", "Tatras", "http://pogoda.topr.pl/download/current/hala.jpeg"},
    {"Hala Gasienicowa - Kasprowy", "Tatras", "http://pogoda.topr.pl/download/current/hgkw.jpeg"},
    {"Piec Stawow - Przedni Staw", "Tatras", "http://pogoda.topr.pl/download/current/psps.jpeg"},
    {"Dolina Chocholowska", "Tatras", "http://pogoda.topr.pl/download/current/dcho.jpeg"},
    {"Czarna Gora - High Tatras", "Tatras", "http://pogoda.topr.pl/download/current/czgr.jpeg"},
    {"Victoria Peak", "Hong Kong", "https://www.hko.gov.hk/wxinfo/aws/hko_mica/vpb/latest_VPB.jpg"},
    {"Central Pier", "Hong Kong", "https://www.hko.gov.hk/wxinfo/aws/hko_mica/cp1/latest_CP1.jpg"},
    {"Snoqualmie Pass, I-90", "USA", "https://images.wsdot.wa.gov/sc/090vc05200.jpg"},
};

#define CAMERA_BUILTIN_COUNT (sizeof(s_builtin) / sizeof(s_builtin[0]))

static void camera__copy(char *out, size_t capacity, const char *text, size_t length) {
    if (length >= capacity) length = capacity - 1;
    memcpy(out, text, length);
    out[length] = '\0';
}

static const char *camera__trim(const char *start, const char *end, size_t *out_length) {
    while (start < end && (*start == ' ' || *start == '\t')) start++;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) end--;
    *out_length = (size_t)(end - start);
    return start;
}

/* "Name|URL", or a bare URL named after its host. */
static void camera__parse_line(camera_list_t *list, const char *line, const char *end) {
    size_t length;
    line = camera__trim(line, end, &length);
    if (length == 0 || line[0] == '#' || list->count == list->capacity) return;
    const char *bar = memchr(line, '|', length);
    const char *url = bar != NULL ? bar + 1 : line;
    size_t url_length;
    url = camera__trim(url, line + length, &url_length);
    if (url_length == 0) return;

    camera_t *camera = &list->items[list->count];
    memset(camera, 0, sizeof(*camera));
    camera__copy(camera->url, sizeof(camera->url), url, url_length);
    if (bar != NULL) {
        size_t name_length;
        const char *name = camera__trim(line, bar, &name_length);
        camera__copy(camera->name, sizeof(camera->name), name, name_length);
    }
    if (camera->name[0] == '\0') {
        const char *host = strstr(camera->url, "://");
        host = host != NULL ? host + 3 : camera->url;
        camera__copy(camera->name, sizeof(camera->name), host, strcspn(host, "/:"));
    }
    camera->place = "Mine";
    camera->user = true;
    list->count++;
}

bruce_result_t camera_list__load(camera_list_t *list) {
    memset(list, 0, sizeof(*list));
    list->capacity = CAMERA_BUILTIN_COUNT + CAMERA_USER_MAX;
    list->items = memory__calloc(list->capacity, sizeof(*list->items));
    if (list->items == NULL) return BRUCE_ERR_NO_MEMORY;
    for (size_t i = 0; i < CAMERA_BUILTIN_COUNT; ++i) {
        camera_t *camera = &list->items[list->count++];
        snprintf(camera->name, sizeof(camera->name), "%s", s_builtin[i].name);
        snprintf(camera->url, sizeof(camera->url), "%s", s_builtin[i].url);
        camera->place = s_builtin[i].place;
    }
    char *text = memory__malloc(CAMERA_FILE_MAX);
    if (text == NULL) return BRUCE_OK;
    size_t size = 0;
    bruce_result_t result = appdata__read(CAMERA_FILE, text, CAMERA_FILE_MAX, &size);
    if (result == BRUCE_OK || result == BRUCE_ERR_RESOURCE_LIMIT) {
        const char *end = text + size;
        for (const char *line = text; line < end;) {
            const char *stop = memchr(line, '\n', (size_t)(end - line));
            if (stop == NULL) stop = end;
            camera__parse_line(list, line, stop);
            line = stop + 1;
        }
    }
    memory__free(text);
    return BRUCE_OK;
}

void camera_list__free(camera_list_t *list) {
    memory__free(list->items);
    memset(list, 0, sizeof(*list));
}

static bruce_result_t camera_list__save(const camera_list_t *list) {
    char *text = memory__malloc(CAMERA_FILE_MAX);
    if (text == NULL) return BRUCE_ERR_NO_MEMORY;
    size_t size = (size_t)snprintf(text, CAMERA_FILE_MAX, "# Cameras: one \"Name|URL\" per line.\n");
    for (size_t i = 0; i < list->count; ++i) {
        const camera_t *camera = &list->items[i];
        if (!camera->user) continue;
        int wrote = snprintf(text + size, CAMERA_FILE_MAX - size, "%s|%s\n", camera->name, camera->url);
        if (wrote < 0 || (size_t)wrote >= CAMERA_FILE_MAX - size) break;
        size += (size_t)wrote;
    }
    bruce_result_t result = appdata__write(CAMERA_FILE, text, size);
    memory__free(text);
    return result;
}

bruce_result_t camera_list__add(camera_list_t *list, const char *name, const char *url) {
    if (list->count == list->capacity) return BRUCE_ERR_RESOURCE_LIMIT;
    camera_t *camera = &list->items[list->count];
    memset(camera, 0, sizeof(*camera));
    /* The file's separators can't be in the name. */
    size_t name_length = strcspn(name, "|\n");
    camera__copy(camera->name, sizeof(camera->name), name, name_length);
    camera__copy(camera->url, sizeof(camera->url), url, strcspn(url, " \n"));
    camera->place = "Mine";
    camera->user = true;
    list->count++;
    bruce_result_t result = camera_list__save(list);
    if (result != BRUCE_OK) list->count--;
    return result;
}

bruce_result_t camera_list__remove(camera_list_t *list, size_t index) {
    if (index >= list->count || !list->items[index].user) return BRUCE_ERR_INVALID_ARGUMENT;
    camera_t removed = list->items[index];
    memmove(&list->items[index], &list->items[index + 1], (list->count - index - 1) * sizeof(*list->items));
    list->count--;
    bruce_result_t result = camera_list__save(list);
    if (result != BRUCE_OK) {
        memmove(&list->items[index + 1], &list->items[index], (list->count - index) * sizeof(*list->items));
        list->items[index] = removed;
        list->count++;
    }
    return result;
}
