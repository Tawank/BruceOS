#pragma once

#include <stddef.h>

#include "core_sdk/result.h"

/** Opens the shared IPv4 device picker. An empty selection returns CANCELLED. */
bruce_result_t network_devices__pick(char *host, size_t capacity);

/** Opens the standalone local device viewer. */
bruce_result_t network_devices__show(void);
