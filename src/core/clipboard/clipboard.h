#pragma once

#include <stddef.h>

/* Returns an owned copy of the clipboard text if it fits within max_bytes. */
char *clipboard__duplicate_text(size_t max_bytes);
