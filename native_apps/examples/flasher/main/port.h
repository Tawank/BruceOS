#pragma once

#include "esp_loader_io.h"

/* esp-serial-flasher's SDIO port on BruceOS's coprocessor API
 * (core_sdk/coprocessor.h): the caller has claimed the coprocessor. */
typedef struct {
    esp_loader_port_t port;
    uint64_t time_end;
} flasher_port_t;

extern const esp_loader_port_ops_t flasher_port_ops;
