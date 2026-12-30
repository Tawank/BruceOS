#include "gps.h"

#include <stdlib.h>
#include <string.h>

#include "hal/hal.h"
#include "core/uart/uart.h"
#include "core_sdk/permission.h"
#include "core_sdk/uart.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "hal/hal_uart.h"

#define GPS__FIELDS_MAX 20
#define GPS__IDLE_MS 30000
#define GPS__RECEIVING_MS 3000
#define GPS__BAUD_SWITCH_MS 3000
#define GPS__KNOTS_TO_KMH 1.852f

static int gps__hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* Splits "$GPRMC,a,,b*hh" into fields in place, keeping empty ones; checks the checksum. */
static int gps__split(char *line, char **fields) {
    if (line[0] != '$') return 0;
    char *star = strchr(line, '*');
    if (star == NULL || gps__hex(star[1]) < 0 || gps__hex(star[2]) < 0) return 0;
    uint8_t sum = 0;
    for (const char *c = line + 1; c < star; ++c) sum ^= (uint8_t)*c;
    if (sum != (uint8_t)(gps__hex(star[1]) << 4 | gps__hex(star[2]))) return 0;
    *star = '\0';
    int count = 0;
    for (char *field = line + 1; count < GPS__FIELDS_MAX; ++field) {
        fields[count++] = field;
        field = strchr(field, ',');
        if (field == NULL) break;
        *field = '\0';
    }
    return count;
}

/* "ddmm.mmmm" or "dddmm.mmmm" with its hemisphere letter. */
static bool gps__coordinate(const char *value, const char *hemisphere, double *out) {
    if (value[0] == '\0' || hemisphere[0] == '\0') return false;
    double raw = strtod(value, NULL);
    double degrees = (int)(raw / 100);
    degrees += (raw - degrees * 100) / 60.0;
    *out = hemisphere[0] == 'S' || hemisphere[0] == 'W' ? -degrees : degrees;
    return true;
}

static int gps__two(const char *text) { return (text[0] - '0') * 10 + (text[1] - '0'); }

static bool gps__digits(const char *text, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (text[i] < '0' || text[i] > '9') return false;
    }
    return true;
}

static bool gps__position(char **fields, int lat, bruce_gps_fix_t *fix) {
    double latitude = 0, longitude = 0;
    if (!gps__coordinate(fields[lat], fields[lat + 1], &latitude) ||
        !gps__coordinate(fields[lat + 2], fields[lat + 3], &longitude))
        return false;
    fix->latitude = latitude;
    fix->longitude = longitude;
    return true;
}

/* $xxRMC,time,status,lat,N,lon,E,knots,course,ddmmyy,... */
static bool gps__rmc(char **fields, int count, bruce_gps_fix_t *fix, bool *out_position) {
    if (count < 10) return false;
    bool active = fields[2][0] == 'A';
    if (active && gps__position(fields, 3, fix)) {
        fix->fix = true;
        *out_position = true;
        if (fields[7][0] != '\0') fix->speed_kmh = strtof(fields[7], NULL) * GPS__KNOTS_TO_KMH;
        if (fields[8][0] != '\0') fix->course_deg = strtof(fields[8], NULL);
    } else if (!active) {
        fix->fix = false;
    }
    if (gps__digits(fields[1], 6) && gps__digits(fields[9], 6)) {
        fix->utc = (bruce_clock_datetime_t){
            .year = (uint16_t)(2000 + gps__two(fields[9] + 4)),
            .month = (uint8_t)gps__two(fields[9] + 2),
            .day = (uint8_t)gps__two(fields[9]),
            .hour = (uint8_t)gps__two(fields[1]),
            .minute = (uint8_t)gps__two(fields[1] + 2),
            .second = (uint8_t)gps__two(fields[1] + 4),
        };
        fix->time_valid = true;
    }
    return true;
}

/* $xxGGA,time,lat,N,lon,E,quality,satellites,hdop,altitude,M,... */
static bool gps__gga(char **fields, int count, bruce_gps_fix_t *fix, bool *out_position) {
    if (count < 10) return false;
    fix->satellites = (uint8_t)atoi(fields[7]);
    if (fields[8][0] != '\0') fix->hdop = strtof(fields[8], NULL);
    if (atoi(fields[6]) == 0) {
        fix->fix = false;
    } else if (gps__position(fields, 2, fix)) {
        fix->fix = true;
        fix->altitude_m = strtof(fields[9], NULL);
        *out_position = true;
    }
    return true;
}

/* $xxGSV,messages,number,in view,...: the first message of each constellation's group carries its count. */
static bool gps__gsv(char **fields, int count, char talker, gps_parser_t *parser) {
    static const char talkers[GPS_PARSER_TALKERS] = {'P', 'L', 'A', 'B', 'Q', 'I'};
    if (count < 4) return false;
    const char *slot = memchr(talkers, talker, sizeof(talkers));
    if (slot == NULL || atoi(fields[2]) != 1) return true;
    parser->in_view[slot - talkers] = (uint8_t)atoi(fields[3]);
    int total = 0;
    for (int i = 0; i < GPS_PARSER_TALKERS; ++i) total += parser->in_view[i];
    parser->fix.satellites_in_view = (uint8_t)(total > 255 ? 255 : total);
    return true;
}

bool gps__parse_sentence(const char *line, gps_parser_t *parser, bool *out_position) {
    char copy[GPS__LINE_MAX];
    char *fields[GPS__FIELDS_MAX];
    size_t len = strcspn(line, "\r\n");
    *out_position = false;
    if (len >= sizeof(copy)) return false;
    memcpy(copy, line, len);
    copy[len] = '\0';
    int count = gps__split(copy, fields);
    if (count == 0 || strlen(fields[0]) != 5) return false;
    const char *type = fields[0] + 2;
    if (strcmp(type, "RMC") == 0) return gps__rmc(fields, count, &parser->fix, out_position);
    if (strcmp(type, "GGA") == 0) return gps__gga(fields, count, &parser->fix, out_position);
    if (strcmp(type, "GSV") == 0) return gps__gsv(fields, count, fields[0][1], parser);
    return false;
}

static const hal_device_t *gps__device(void) {
    const hal_device_t *device = hal_device_find("gps");
    return hal_device_ready(device) ? device : NULL;
}

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_task;
static bool s_on;
static uint64_t s_read_at;
static uint64_t s_data_at;
static uint64_t s_position_at;
static gps_parser_t s_parser;

static uint64_t gps__now(void) { return (uint64_t)(esp_timer_get_time() / 1000); }

/* Nothing to do on boards that power it always. */
static void gps__power(bool on) { (void)hal_device_power(gps__device(), on); }

void gps__power_off(void) { gps__power(false); }

bool gps__is_on(void) { return s_on; }

bool gps__frame(gps_line_buffer_t *buffer, char byte) {
    if (byte == '$') buffer->length = 0;
    if (byte == '\n') {
        buffer->line[buffer->length] = '\0';
        buffer->length = 0;
        return true;
    }
    if (buffer->length + 1 < sizeof(buffer->line)) buffer->line[buffer->length++] = byte;
    return false;
}

static void gps__line(const char *line) {
    bool position = false;
    portENTER_CRITICAL(&s_mux);
    gps_parser_t parser = s_parser;
    portEXIT_CRITICAL(&s_mux);
    if (!gps__parse_sentence(line, &parser, &position)) return;
    uint64_t now = gps__now();
    portENTER_CRITICAL(&s_mux);
    s_parser = parser;
    s_data_at = now;
    if (position) s_position_at = now;
    portEXIT_CRITICAL(&s_mux);
}

/* Reads sentences while someone polls gps__read(); without data it tries the other usual baud rate. */
static void gps__receive(bruce_uart_id_t uart, const hal_uart_config_t *cfg) {
    uint32_t baud = cfg->baud;
    uint64_t baud_at = gps__now();
    gps_line_buffer_t frame = {0};
    uint8_t buffer[128];
    for (;;) {
        uint64_t now = gps__now();
        portENTER_CRITICAL(&s_mux);
        bool idle = now - s_read_at > GPS__IDLE_MS;
        uint64_t data_at = s_data_at;
        portEXIT_CRITICAL(&s_mux);
        if (idle) return;
        if (cfg->fallback_baud != 0 && now - baud_at > GPS__BAUD_SWITCH_MS && now - data_at > GPS__BAUD_SWITCH_MS) {
            baud = baud == cfg->baud ? cfg->fallback_baud : cfg->baud;
            uart__set_baud(uart, baud);
            baud_at = now;
        }
        size_t count = 0;
        uart__read(uart, buffer, sizeof(buffer), 100, &count);
        for (size_t i = 0; i < count; ++i) {
            if (gps__frame(&frame, (char)buffer[i])) gps__line(frame.line);
        }
    }
}

static void gps__task(void *context) {
    (void)context;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const hal_device_t *device = gps__device();
        (void)hal_device_power(device, true);
        bruce_uart_id_t uart;
        if (uart__bind_device(device, 1024, &uart) == BRUCE_OK) {
            gps__receive(uart, device->config);
            uart__unbind(uart);
        }
        (void)hal_device_power(device, false);
        portENTER_CRITICAL(&s_mux);
        s_on = false;
        s_parser = (gps_parser_t){0};
        s_data_at = s_position_at = 0;
        portEXIT_CRITICAL(&s_mux);
    }
}

/* Created by the first reader; the others wait for it. */
static bool gps__start_task(void) {
    static bool s_creating;
    portENTER_CRITICAL(&s_mux);
    bool create = !s_creating;
    s_creating = true;
    portEXIT_CRITICAL(&s_mux);
    if (create && xTaskCreate(gps__task, "gps", 3072, NULL, 5, &s_task) != pdPASS) {
        portENTER_CRITICAL(&s_mux);
        s_creating = false;
        portEXIT_CRITICAL(&s_mux);
        return false;
    }
    while (s_task == NULL) vTaskDelay(1);
    return true;
}

bool gps__is_available(void) { return gps__device() != NULL; }

bruce_result_t gps__read(bruce_gps_fix_t *out) {
    bruce_result_t permission = permission__check(BRUCE_PERMISSION_GPS);
    if (permission != BRUCE_OK) return permission;
    if (out == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (!gps__is_available()) {
        *out = (bruce_gps_fix_t){0};
        return BRUCE_ERR_UNSUPPORTED;
    }
    if (!gps__start_task()) return BRUCE_ERR_NO_MEMORY;
    uint64_t now = gps__now();
    portENTER_CRITICAL(&s_mux);
    s_read_at = now;
    bool wake = !s_on;
    s_on = true;
    *out = s_parser.fix;
    out->receiving = s_data_at != 0 && now - s_data_at < GPS__RECEIVING_MS;
    out->age_ms = s_position_at != 0 ? (uint32_t)(now - s_position_at) : 0;
    portEXIT_CRITICAL(&s_mux);
    if (wake) xTaskNotifyGive(s_task);
    return BRUCE_OK;
}
