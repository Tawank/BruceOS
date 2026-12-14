#include "hal/hal_usb.h"

#include <stdatomic.h>

#include "hal/usb_dwc_hal.h"

/* HCD holds its lock while allocating and freeing channels. Publish both
 * counts together so readers get a consistent snapshot. */
static atomic_uint s_channels;
static atomic_uint s_refusals;
/* One entry per four-bit hardware channel index. Zero means free. */
static atomic_uchar s_channel_owners[16];

bool __real_usb_dwc_hal_chan_alloc(usb_dwc_hal_context_t *, usb_dwc_hal_chan_t *, void *);
void __real_usb_dwc_hal_chan_set_ep_char(usb_dwc_hal_context_t *, usb_dwc_hal_chan_t *, usb_dwc_hal_ep_char_t *);
void __real_usb_dwc_hal_chan_free(usb_dwc_hal_context_t *, usb_dwc_hal_chan_t *);

static void hal_usb__record_channels(const usb_dwc_hal_context_t *hal) {
    atomic_store_explicit(&s_channels, (hal->constant_config.chan_num_total << 8) | hal->channels.num_allocated,
                          memory_order_relaxed);
}

/* Every pipe of every device gets its channel here; it fails only when none is left. */
bool __wrap_usb_dwc_hal_chan_alloc(usb_dwc_hal_context_t *hal, usb_dwc_hal_chan_t *channel, void *context) {
    bool allocated = __real_usb_dwc_hal_chan_alloc(hal, channel, context);
    if (!allocated) atomic_fetch_add_explicit(&s_refusals, 1, memory_order_relaxed);
    return allocated;
}

void __wrap_usb_dwc_hal_chan_set_ep_char(usb_dwc_hal_context_t *hal, usb_dwc_hal_chan_t *channel,
                                        usb_dwc_hal_ep_char_t *endpoint) {
    __real_usb_dwc_hal_chan_set_ep_char(hal, channel, endpoint);
    atomic_store_explicit(&s_channel_owners[channel->flags.chan_idx], endpoint->dev_addr + 1, memory_order_relaxed);
    hal_usb__record_channels(hal);
}

void __wrap_usb_dwc_hal_chan_free(usb_dwc_hal_context_t *hal, usb_dwc_hal_chan_t *channel) {
    atomic_store_explicit(&s_channel_owners[channel->flags.chan_idx], 0, memory_order_relaxed);
    __real_usb_dwc_hal_chan_free(hal, channel);
    hal_usb__record_channels(hal);
}

hal_usb_channels_t hal_usb_host_channels(void) {
    unsigned channels = atomic_load_explicit(&s_channels, memory_order_relaxed);
    return (hal_usb_channels_t){.used = channels & 0xFF, .total = (channels >> 8) & 0xFF};
}

unsigned hal_usb_host_refusals(void) { return atomic_load_explicit(&s_refusals, memory_order_relaxed); }

uint8_t hal_usb_host_device_channels(uint8_t address) {
    uint8_t count = 0;
    for (unsigned i = 0; i < sizeof(s_channel_owners) / sizeof(s_channel_owners[0]); ++i) {
        count += atomic_load_explicit(&s_channel_owners[i], memory_order_relaxed) == address + 1;
    }
    return count;
}
