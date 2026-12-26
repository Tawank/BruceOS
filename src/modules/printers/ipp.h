#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "core_sdk/result.h"

typedef struct {
    unsigned formats;
    unsigned state;
    int http_status;
} printer_status_t;

bruce_result_t printers__query(const char *uri, const char *trust_pem, bool skip_verify, printer_status_t *status, bool *certificate_error);
bruce_result_t printers__print(const char *uri, const char *trust_pem, bool skip_verify, const char *path, const char *format);
const char *printers__format(const char *path);

#define PRINTERS_EXTENSIONS ".pdf,.jpg,.jpeg,.png,.txt,.gif"

bool printers__supports_format(const printer_status_t *status, const char *mime);
void printers__format_summary(const printer_status_t *status, char *out, size_t capacity);
