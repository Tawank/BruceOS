#pragma once

#include <stdint.h>

typedef struct {
    uint8_t used;
    uint8_t total;
} hal_usb_channels_t;

/* USB OTG targets: snapshot of the host controller's channel allocation.
 * Both counts are zero until the controller first allocates a channel. */
hal_usb_channels_t hal_usb_host_channels(void);
