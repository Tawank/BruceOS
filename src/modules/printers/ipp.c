#include "ipp.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509.h"

#include "core_sdk/memory.h"
#include "core_sdk/permission.h"
#include "core_sdk/storage.h"

#define IPP_URI_SIZE 384
#define IPP_BUFFER_SIZE 4096

static const struct {
    const char *extension;
    const char *mime;
    const char *label;
} ipp__formats[] = {
    {".pdf", "application/pdf", "PDF"},
    {".jpg", "image/jpeg", "JPEG"},
    {".png", "image/png", "PNG"},
    {".txt", "text/plain", "TXT"},
    {".gif", "image/gif", "GIF"},
};

static unsigned ipp__format_bit(const char *mime, size_t length) {
    for (size_t i = 0; i < sizeof(ipp__formats) / sizeof(ipp__formats[0]); ++i) {
        const char *candidate = ipp__formats[i].mime;
        if (strlen(candidate) == length && strncasecmp(candidate, mime, length) == 0) return 1u << i;
    }
    return 0;
}

const char *printers__format(const char *path) {
    const char *ext = strrchr(path, '.');
    if (!ext) return NULL;
    if (strcasecmp(ext, ".jpeg") == 0) ext = ".jpg";
    for (size_t i = 0; i < sizeof(ipp__formats) / sizeof(ipp__formats[0]); ++i) {
        if (strcasecmp(ext, ipp__formats[i].extension) == 0) return ipp__formats[i].mime;
    }
    return NULL;
}

bool printers__supports_format(const printer_status_t *status, const char *mime) {
    return mime && (status->formats & ipp__format_bit(mime, strlen(mime))) != 0;
}

void printers__format_summary(const printer_status_t *status, char *out, size_t capacity) {
    if (!capacity) return;
    if (!status->formats) {
        snprintf(out, capacity, "No supported file formats");
        return;
    }
    size_t used = 0;
    out[0] = '\0';
    for (size_t i = 0; i < sizeof(ipp__formats) / sizeof(ipp__formats[0]); ++i) {
        if (!(status->formats & (1u << i))) continue;
        int written = snprintf(out + used, capacity - used, "%s%s", used ? ", " : "", ipp__formats[i].label);
        if (written < 0 || (size_t)written >= capacity - used) break;
        used += (size_t)written;
    }
}

static void ipp__string(uint8_t **out, const char *value) {
    size_t size = strlen(value);
    *(*out)++ = size >> 8;
    *(*out)++ = size & 255;
    memcpy(*out, value, size);
    *out += size;
}

static void ipp__attribute(uint8_t **out, uint8_t tag, const char *name, const char *value) {
    *(*out)++ = tag;
    ipp__string(out, name);
    ipp__string(out, value);
}

static bool ipp__equals(const uint8_t *value, size_t length, const char *expected) {
    return strlen(expected) == length && memcmp(value, expected, length) == 0;
}

static void ipp__copy_text(char *out, size_t capacity, const uint8_t *value, size_t length) {
    size_t count = length < capacity - 1 ? length : capacity - 1;
    for (size_t i = 0; i < count; ++i) {
        out[i] = value[i] < ' ' || value[i] == 127 ? ' ' : (char)value[i];
    }
    out[count] = 0;
}

static bool ipp__parse(const uint8_t *data, size_t size, printer_status_t *status) {
    const uint8_t request_id[] = {0, 0, 0, 1};
    if (size < 9 || (data[0] != 1 && data[0] != 2) || data[2] != 0 ||
        memcmp(data + 4, request_id, sizeof(request_id)) != 0) return false;

    enum { OTHER, FORMATS, STATE, ACCEPTING, COLOR, SIDES, MODEL, MEDIA, SCALING } attribute = OTHER;
    static const char *const names[] = {
        [FORMATS] = "document-format-supported", [STATE] = "printer-state",
        [ACCEPTING] = "printer-is-accepting-jobs", [COLOR] = "color-supported",
        [SIDES] = "sides-supported", [MODEL] = "printer-make-and-model", [MEDIA] = "media-default",
        [SCALING] = "print-scaling-supported",
    };
    for (size_t pos = 8; pos < size;) {
        uint8_t tag = data[pos++];
        if (tag == 3) return true;
        if (tag < 0x10) {
            attribute = OTHER;
            continue;
        }
        if (size - pos < 2) return false;
        size_t name_size = ((unsigned)data[pos] << 8) | data[pos + 1];
        pos += 2;
        if (name_size > size - pos) return false;
        if (name_size) {
            attribute = OTHER;
            for (unsigned i = FORMATS; i <= SCALING; ++i) {
                if (ipp__equals(data + pos, name_size, names[i])) {
                    attribute = i;
                    break;
                }
            }
        }
        pos += name_size;
        if (size - pos < 2) return false;
        size_t value_size = ((unsigned)data[pos] << 8) | data[pos + 1];
        pos += 2;
        if (value_size > size - pos) return false;
        if (status) {
            const uint8_t *value = data + pos;
            switch (attribute) {
                case FORMATS:
                    if (tag == 0x49) status->formats |= ipp__format_bit((const char *)value, value_size);
                    break;
                case STATE:
                    if (tag == 0x23 && value_size == 4) status->state = value[3];
                    break;
                case ACCEPTING:
                    if (tag == 0x22 && value_size == 1) {
                        status->accepting_known = true;
                        status->accepting = value[0] != 0;
                    }
                    break;
                case COLOR:
                    if (tag == 0x22 && value_size == 1) {
                        status->color_known = true;
                        status->color = value[0] != 0;
                    }
                    break;
                case SIDES:
                    if (tag == 0x44) {
                        status->duplex_known = true;
                        status->duplex |= ipp__equals(value, value_size, "two-sided-long-edge") ||
                                          ipp__equals(value, value_size, "two-sided-short-edge");
                    }
                    break;
                case MODEL:
                    if (tag == 0x41) ipp__copy_text(status->model, sizeof(status->model), value, value_size);
                    break;
                case MEDIA:
                    if (tag == 0x44 || tag == 0x42)
                        ipp__copy_text(status->default_media, sizeof(status->default_media), value, value_size);
                    break;
                case SCALING:
                    if (tag == 0x44) {
                        status->fit_supported |= ipp__equals(value, value_size, "fit");
                        status->auto_fit_supported |= ipp__equals(value, value_size, "auto-fit");
                    }
                    break;
                default: break;
            }
        }
        pos += value_size;
    }
    return false;
}

static bool ipp__http_url(const char *uri, char *url, size_t size) {
    bool tls = strncmp(uri, "ipps://", 7) == 0;
    if (!tls && strncmp(uri, "ipp://", 6) != 0) return false;
    const char *host = uri + (tls ? 7 : 6);
    const char *path = strchr(host, '/');
    if (!path || path == host || !path[1] ||
        strpbrk(host, " \t\r\n@#") || strlen(uri) >= IPP_URI_SIZE) return false;
    bool explicit_port = path[-1] != ']' && memchr(host, ':', path - host) != NULL;
    if (*host == '[') {
        const char *end = memchr(host, ']', path - host);
        if (!end || (end + 1 != path && end[1] != ':')) return false;
        explicit_port = end + 1 != path;
    }
    int written = snprintf(url, size, "%s://%.*s%s%s", tls ? "https" : "http",
                           (int)(path - host), host, explicit_port ? "" : ":631", path);
    return written > 0 && (size_t)written < size;
}

static bool ipp__write(esp_http_client_handle_t client, const void *data, size_t size) {
    const char *bytes = data;
    while (size) {
        int sent = esp_http_client_write(client, bytes, size);
        if (sent <= 0) return false;
        bytes += sent;
        size -= sent;
    }
    return true;
}

static esp_err_t ipp__skip_certificate_verification(void *tls_config) {
    mbedtls_ssl_conf_authmode(tls_config, MBEDTLS_SSL_VERIFY_NONE);
    return ESP_OK;
}

static bruce_result_t ipp__request(const char *uri, const char *trust_pem, bool skip_verify, const char *path,
                                   const void *document, size_t document_size, const char *format, const char *scaling,
                                   printer_status_t *status, bool *certificate_error) {
    bruce_result_t result = permission__check(BRUCE_PERMISSION_HTTP);
    if (result != BRUCE_OK) return result;

    char url[IPP_URI_SIZE + 12];
    if (!ipp__http_url(uri, url, sizeof(url))) {
        ESP_LOGW("printers", "Invalid printer queue URI");
        return BRUCE_ERR_INVALID_ARGUMENT;
    }
    bool print = path || document;
    const char *operation = print ? "Print-Job" : "Get-Printer-Attributes";

    uint8_t *buffer = memory__malloc(IPP_BUFFER_SIZE);
    if (!buffer) return BRUCE_ERR_NO_MEMORY;

    const uint8_t header[] = {1, 1, 0, print ? 2 : 11, 0, 0, 0, 1, 1};
    memcpy(buffer, header, sizeof(header));
    uint8_t *end = buffer + sizeof(header);
    ipp__attribute(&end, 0x47, "attributes-charset", "utf-8");
    ipp__attribute(&end, 0x48, "attributes-natural-language", "en");
    ipp__attribute(&end, 0x45, "printer-uri", uri);
    if (print) {
        ipp__attribute(&end, 0x42, "requesting-user-name", "BruceOS");
        ipp__attribute(&end, 0x49, "document-format", format);
    } else {
        ipp__attribute(&end, 0x44, "requested-attributes", "document-format-supported");
        ipp__attribute(&end, 0x44, "", "printer-state");
        ipp__attribute(&end, 0x44, "", "printer-is-accepting-jobs");
        ipp__attribute(&end, 0x44, "", "color-supported");
        ipp__attribute(&end, 0x44, "", "sides-supported");
        ipp__attribute(&end, 0x44, "", "printer-make-and-model");
        ipp__attribute(&end, 0x44, "", "media-default");
        ipp__attribute(&end, 0x44, "", "print-scaling-supported");
    }
    if (scaling) {
        *end++ = 2; // Job attributes group.
        ipp__attribute(&end, 0x44, "print-scaling", scaling);
    }
    *end++ = 3;
    size_t prefix_size = end - buffer;

    bruce_file_id_t file;
    bool file_open = false;
    uint64_t remaining = document_size;
    esp_http_client_handle_t client = NULL;
    const char *phase = "opening document";
    result = BRUCE_ERR_IO;
    if (path) {
        result = storage__open(path, BRUCE_STORAGE_OPEN_READ, &file);
        if (result != BRUCE_OK) goto cleanup;
        file_open = true;
        result = storage__seek(file, 0, SEEK_END, &remaining);
        if (result != BRUCE_OK) goto cleanup;
        result = storage__seek(file, 0, SEEK_SET, NULL);
        if (result != BRUCE_OK) goto cleanup;
    }
    if (print && (!remaining || remaining > INT_MAX - prefix_size)) {
        result = BRUCE_ERR_RESOURCE_LIMIT;
        goto cleanup;
    }

    result = BRUCE_ERR_IO;
    const esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 10000,
        .disable_auto_redirect = true,
        .cert_pem = trust_pem,
        .crt_bundle_attach = trust_pem ? NULL : (skip_verify ? ipp__skip_certificate_verification
                                                            : esp_crt_bundle_attach),
    };
    phase = "preparing HTTP request";
    client = esp_http_client_init(&config);
    if (!client || esp_http_client_set_header(client, "Content-Type", "application/ipp") != ESP_OK)
        goto cleanup;

    phase = "opening HTTP connection";
    esp_err_t err = esp_http_client_open(client, (int)(prefix_size + remaining));
    if (err != ESP_OK) {
        ESP_LOGW("printers", "%s: %s", operation, esp_err_to_name(err));
        goto cleanup;
    }
    phase = "writing IPP request";
    if (!ipp__write(client, buffer, prefix_size)) goto cleanup;

    while (remaining) {
        size_t count = remaining < IPP_BUFFER_SIZE ? (size_t)remaining : IPP_BUFFER_SIZE;
        const void *chunk;
        if (document) {
            chunk = (const uint8_t *)document + (document_size - (size_t)remaining);
        } else {
            if (storage__read(file, buffer, count, &count) != BRUCE_OK || !count) goto cleanup;
            chunk = buffer;
        }
        if (!ipp__write(client, chunk, count)) goto cleanup;
        remaining -= count;
    }

    phase = "reading HTTP headers";
    if (esp_http_client_fetch_headers(client) < 0) goto cleanup;
    int http_status = esp_http_client_get_status_code(client);
    if (status) status->http_status = http_status;
    if (http_status != 200) {
        ESP_LOGW("printers", "%s returned HTTP %d", operation, http_status);
        phase = "HTTP status";
        goto cleanup;
    }

    phase = "reading IPP response";
    size_t size = 0;
    while (size < IPP_BUFFER_SIZE) {
        int count = esp_http_client_read(client, (char *)buffer + size, IPP_BUFFER_SIZE - size);
        if (count < 0) goto cleanup;
        if (!count) break;
        size += count;
    }
    if (ipp__parse(buffer, size, status)) {
        result = BRUCE_OK;
    } else {
        phase = "validating IPP response";
        if (size >= 8 && (buffer[0] == 1 || buffer[0] == 2)) {
            ESP_LOGW("printers", "%s returned IPP %u.%u status 0x%04x (%zu bytes)", operation,
                     (unsigned)buffer[0], (unsigned)buffer[1],
                     ((unsigned)buffer[2] << 8) | buffer[3], size);
        } else {
            ESP_LOGW("printers", "%s returned an invalid IPP response (%zu bytes)", operation, size);
        }
    }

cleanup:
    if (result != BRUCE_OK) ESP_LOGW("printers", "%s failed while %s (%d)", operation, phase, (int)result);
    if (client) {
        if (result != BRUCE_OK && certificate_error && strncmp(uri, "ipps://", 7) == 0) {
            int tls_error = 0;
            int flags = 0;
            (void)esp_http_client_get_and_clear_last_tls_error(client, &tls_error, &flags);
            // ESP-TLS can store the magnitude of the negative mbedTLS error.
            if (tls_error > 0) tls_error = -tls_error;
            *certificate_error = flags != 0 || tls_error == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED ||
                                 tls_error == MBEDTLS_ERR_X509_FATAL_ERROR;
        }
        esp_http_client_cleanup(client);
    }
    if (file_open) storage__close(file);
    memory__free(buffer);
    return result;
}

bruce_result_t printers__query(const char *uri, const char *trust_pem, bool skip_verify, printer_status_t *status,
                              bool *certificate_error) {
    *status = (printer_status_t){0};
    *certificate_error = false;
    return ipp__request(uri, trust_pem, skip_verify, NULL, NULL, 0, NULL, NULL, status, certificate_error);
}

bruce_result_t printers__print(const char *uri, const char *trust_pem, bool skip_verify, const char *path, const char *format) {
    return ipp__request(uri, trust_pem, skip_verify, path, NULL, 0, format, NULL, NULL, NULL);
}


bruce_result_t printers__print_jpeg(const char *uri, const char *trust_pem, bool skip_verify,
                                   const void *data, size_t size, const printer_status_t *capabilities) {
    if (!data || !size) return BRUCE_ERR_INVALID_ARGUMENT;
    const char *scaling = capabilities->fit_supported ? "fit" : capabilities->auto_fit_supported ? "auto-fit" : NULL;
    return ipp__request(uri, trust_pem, skip_verify, NULL, data, size, "image/jpeg", scaling, NULL, NULL);
}
