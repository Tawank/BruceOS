#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "core_sdk/result.h"

typedef struct {
    unsigned formats;
    unsigned state;
    int http_status;
    bool accepting_known, accepting;
    bool color_known, color;
    bool duplex_known, duplex;
    bool fit_supported, auto_fit_supported;
    char model[80];
    char default_media[64];
} printer_status_t;

bruce_result_t printers__query(const char *uri, const char *trust_pem, bool skip_verify, printer_status_t *status, bool *certificate_error);
bruce_result_t printers__print(const char *uri, const char *trust_pem, bool skip_verify, const char *path, const char *format);
const char *printers__format(const char *path);

#define PRINTERS_EXTENSIONS ".pdf,.jpg,.jpeg,.png,.txt,.gif"

bool printers__supports_format(const printer_status_t *status, const char *mime);
void printers__format_summary(const printer_status_t *status, char *out, size_t capacity);


bruce_result_t printers__print_jpeg(const char *uri, const char *trust_pem, bool skip_verify,
                                   const void *data, size_t size, const printer_status_t *capabilities);
