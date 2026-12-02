#pragma once

#include <stdbool.h>

#include "core_sdk/usb.h"

/* The ESP32-S3 has one USB PHY: the serial console (USB Serial/JTAG) and
 * the OTG controller (host or device) take turns on it. */

/* Takes the PHY back from the console before the OTG controller claims it. */
void usb__console_detach(void);
/* Gives the PHY back to the console once the OTG controller let go of it. */
void usb__console_attach(void);

/* core/usb/usb_device.c: Drive, MTP and HID. One at a time; the caller
 * (core/usb/usb.c) serializes them and stops Host first. */
bool usb_device__supported(bruce_usb_mode_t mode);
bruce_result_t usb_device__start(bruce_usb_mode_t mode);
void usb_device__stop(void);
/* The running device mode, or BRUCE_USB_MODE_CONSOLE. */
bruce_usb_mode_t usb_device__mode(void);
bool usb_device__connected(void);

/* Applies the remembered mode; main.c calls it once storage is mounted. */
void usb__init(void);
