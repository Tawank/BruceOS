#pragma once

/* Between the USB host task (core/usb/usb_host.c) and the device drivers it
 * runs itself. Targets with USB OTG only: the USB host library's types. */

#include <stdbool.h>
#include <stdint.h>

#include "usb/usb_host.h"

/* core/usb/usb_host.c, the USB host task only: a control transfer to a
 * device the session opened, waited for while the task keeps serving the
 * stack. An IN request reads up to `length` bytes into `data` (the count in
 * *received, if given); an OUT one sends `length` bytes from it. */
bool usb_host__control(usb_device_handle_t device, uint8_t request_type, uint8_t request, uint16_t value,
                       uint16_t index, void *data, uint16_t length, uint16_t *received);
/* Serves the stack once (some milliseconds): transfer callbacks run in it. */
void usb_host__step(void);

/* Host task only. Identifies one attachment so a stale menu cannot release a replacement. */
uint32_t usb_host__new_release_id(void);
void usb_host__mark_released(uint8_t address);
uint32_t usb_drive__release_id(uint8_t address);
bool usb_drive__release(uint32_t id);

/* core/usb/usb_ethernet.c: USB Ethernet adapters in CDC-ECM mode, as the
 * interface "USB_ETH" (NETWORK__USB_ETHERNET_KEY). Realtek RTL815x ones
 * (TP-Link UE300 and the like) start in a vendor mode; the enumeration
 * filter picks their ECM configuration instead. All in the USB host task. */
bool usb_ethernet__enum_filter(const usb_device_desc_t *device, uint8_t *configuration);
/* Whether the device is an Ethernet adapter, for telling the user. */
bool usb_ethernet__is_adapter(const usb_device_desc_t *device, const usb_config_desc_t *config);
/* Takes the session's device if it's an ECM adapter; false leaves it. */
bool usb_ethernet__open(usb_host_client_handle_t client, usb_device_handle_t device,
                        const usb_device_desc_t *descriptor, const usb_config_desc_t *config);
void usb_ethernet__poll(void);
/* Lends the optional link-notification channel to USB input when the
 * controller is out of channels. The bulk data interfaces stay claimed. */
bool usb_ethernet__pause_notifications(void);

/* The USB host task: a device just got no channel, which that task is about
 * to notify. Whoever failed for it has nothing to add. */
bool usb_host__out_of_channels(void);

/* The USB host task: what was refused since hal_usb_host_refusals() gave
 * `before` was optional, or worked out otherwise; nothing to notify. */
void usb_host__ignore_refusals(unsigned before);
void usb_ethernet__resume_notifications(void);
/* Takes the interface down and lets go of the adapter's interfaces; the
 * caller closes the device. */
void usb_ethernet__close(void);
