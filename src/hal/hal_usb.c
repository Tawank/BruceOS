#include "hal/hal_usb.h"

#include <stdatomic.h>

#include "hal/usb_dwc_hal.h"

/* HCD holds its lock while allocating and freeing channels. Publish both
 * counts together so readers get a consistent snapshot. */
static atomic_uint s_channels;

bool __real_usb_dwc_hal_chan_alloc(usb_dwc_hal_context_t *, usb_dwc_hal_chan_t *, void *);
void __real_usb_dwc_hal_chan_free(usb_dwc_hal_context_t *, usb_dwc_hal_chan_t *);

static void hal_usb__record_channels(const usb_dwc_hal_context_t *hal) {
    atomic_store_explicit(&s_channels, (hal->constant_config.chan_num_total << 8) | hal->channels.num_allocated,
                          memory_order_relaxed);
}

bool __wrap_usb_dwc_hal_chan_alloc(usb_dwc_hal_context_t *hal, usb_dwc_hal_chan_t *channel, void *context) {
    bool allocated = __real_usb_dwc_hal_chan_alloc(hal, channel, context);
    hal_usb__record_channels(hal);
    return allocated;
}

void __wrap_usb_dwc_hal_chan_free(usb_dwc_hal_context_t *hal, usb_dwc_hal_chan_t *channel) {
    __real_usb_dwc_hal_chan_free(hal, channel);
    hal_usb__record_channels(hal);
}

hal_usb_channels_t hal_usb_host_channels(void) {
    unsigned channels = atomic_load_explicit(&s_channels, memory_order_relaxed);
    return (hal_usb_channels_t){.used = channels & 0xFF, .total = (channels >> 8) & 0xFF};
}
