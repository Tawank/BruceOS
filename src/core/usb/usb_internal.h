#pragma once

#include <stdbool.h>

#include "core_sdk/usb.h"

/* The ESP32-S3 has one USB PHY: the serial console (USB Serial/JTAG) and
 * the OTG controller (host or device) take turns on it. */

/* Takes the PHY back from the console before the OTG controller claims it. */
void usb__console_detach(void);
/* Gives the PHY back to the console once the OTG controller let go of it. */
void usb__console_attach(void);

/* core/usb/usb_host.c: whether the board can power a device on the port,
 * through a charger's OTG boost or its "usb_host" HAL device. */
bool usb_host__supported(void);
/* Host keeps waiting for devices instead of stopping, and is the port's
 * default mode (usb__host_by_default()). */
bool usb_host__stays_on(void);

/* core/usb/usb_serial.c: an app has a serial adapter open, so Host keeps
 * running without a keyboard or mouse; and Host stopping, which lets go of it. */
bool usb_serial__holds_host(void);
void usb_serial__host_stopping(void);

/* core/usb/usb_drive.c: pendrives, mounted at /usb (core/storage). The USB
 * host task starts the driver, polls it (opening and mounting happen there),
 * and stops it; a mounted drive keeps Host running. usb_drive__eject()
 * unmounts it to unplug safely: BRUCE_ERR_NOT_FOUND when none is mounted. */
void usb_drive__host_started(void);
void usb_drive__poll(void);
bool usb_drive__holds_host(void);
void usb_drive__host_stopping(void);
bruce_result_t usb_drive__eject(unsigned index);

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
