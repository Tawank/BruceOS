#pragma once

#include <stdint.h>

typedef struct {
    uint8_t used;
    uint8_t total;
} hal_usb_channels_t;

/* USB OTG targets: snapshot of the host controller's channel allocation.
 * Both counts are zero until the controller first allocates a channel. */
hal_usb_channels_t hal_usb_host_channels(void);

/* How many times a channel was asked for with none left, since boot. ESP-IDF
 * reports that as ESP_ERR_NOT_SUPPORTED, as it does other things. */
unsigned hal_usb_host_refusals(void);

/* Number of allocated hardware channels targeting this USB address. */
uint8_t hal_usb_host_device_channels(uint8_t address);
