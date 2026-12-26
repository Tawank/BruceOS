#pragma once

#include "core_sdk/result.h"

bruce_result_t printers__image_preview(const char *path, const char *media, unsigned *scale);

bruce_result_t printers__text_preview(const char *path, const char *media, unsigned *scale);
