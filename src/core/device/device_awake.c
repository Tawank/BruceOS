#include "core/cellular/cellular.h"
#include "core/device/device.h"
#include "core/gps/gps.h"
#include "core/process/process.h"
#include "core_sdk/audio.h"
#include "core_sdk/device.h"
#include "core_sdk/process.h"
#include "core_sdk/usb.h"
#include "core_sdk/wifi.h"

#include <stdint.h>

#include "sdkconfig.h"
#if CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
#include "driver/usb_serial_jtag.h"
#endif
#include "freertos/FreeRTOS.h"

#define DEVICE__AWAKE_HOLDERS 8

/* Processes holding the device awake; a slot clears when its process ends. */
static struct {
    bruce_process_id_t process;
    bruce_resource_id_t resource;
} s_holders[DEVICE__AWAKE_HOLDERS];
static portMUX_TYPE s_holders_lock = portMUX_INITIALIZER_UNLOCKED;

static int device__holder_slot(bruce_process_id_t process) {
    for (int i = 0; i < DEVICE__AWAKE_HOLDERS; ++i) {
        if (s_holders[i].process == process) return i;
    }
    return -1;
}

static void device__holder_cleanup(void *context) {
    int slot = (int)(intptr_t)context;
    portENTER_CRITICAL(&s_holders_lock);
    s_holders[slot].process = BRUCE_PROCESS_ID_INVALID;
    s_holders[slot].resource = BRUCE_RESOURCE_ID_INVALID;
    portEXIT_CRITICAL(&s_holders_lock);
}

bruce_result_t device__prevent_sleep(bool prevent) {
    bruce_process_id_t self = process__current_id();
    if (self == BRUCE_PROCESS_ID_INVALID) return BRUCE_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_holders_lock);
    int slot = device__holder_slot(self);
    if (!prevent) {
        bruce_resource_id_t resource = slot >= 0 ? s_holders[slot].resource : BRUCE_RESOURCE_ID_INVALID;
        if (slot >= 0) {
            s_holders[slot].process = BRUCE_PROCESS_ID_INVALID;
            s_holders[slot].resource = BRUCE_RESOURCE_ID_INVALID;
        }
        portEXIT_CRITICAL(&s_holders_lock);
        if (resource != BRUCE_RESOURCE_ID_INVALID) (void)process_registry__resource_release(resource);
        return BRUCE_OK;
    }
    if (slot < 0) {
        slot = device__holder_slot(BRUCE_PROCESS_ID_INVALID);
        if (slot >= 0) s_holders[slot].process = self;
    } else {
        slot = -2; /* Already held. */
    }
    portEXIT_CRITICAL(&s_holders_lock);
    if (slot == -2) return BRUCE_OK;
    if (slot < 0) return BRUCE_ERR_RESOURCE_LIMIT;
    bruce_resource_id_t resource = process_registry__resource_register(device__holder_cleanup, (void *)(intptr_t)slot);
    if (resource == BRUCE_RESOURCE_ID_INVALID) {
        device__holder_cleanup((void *)(intptr_t)slot);
        return BRUCE_ERR_NO_MEMORY;
    }
    s_holders[slot].resource = resource;
    return BRUCE_OK;
}

bool device__app_awake(void) {
    portENTER_CRITICAL(&s_holders_lock);
    bool held = false;
    for (int i = 0; i < DEVICE__AWAKE_HOLDERS; ++i) held |= s_holders[i].process != BRUCE_PROCESS_ID_INVALID;
    portEXIT_CRITICAL(&s_holders_lock);
    return held;
}

#define DEVICE__WAKE_TIMES 8

/* Processes' device__wake_at() times; a slot clears when its process ends. */
static struct {
    bruce_process_id_t process;
    bruce_resource_id_t resource;
    uint64_t at_ms;
} s_wake_times[DEVICE__WAKE_TIMES];

static int device__wake_slot(bruce_process_id_t process) {
    for (int i = 0; i < DEVICE__WAKE_TIMES; ++i) {
        if (s_wake_times[i].process == process) return i;
    }
    return -1;
}

static void device__wake_cleanup(void *context) {
    int slot = (int)(intptr_t)context;
    portENTER_CRITICAL(&s_holders_lock);
    s_wake_times[slot].process = BRUCE_PROCESS_ID_INVALID;
    s_wake_times[slot].resource = BRUCE_RESOURCE_ID_INVALID;
    s_wake_times[slot].at_ms = 0;
    portEXIT_CRITICAL(&s_holders_lock);
}

bruce_result_t device__wake_at(uint64_t at_ms) {
    bruce_process_id_t self = process__current_id();
    if (self == BRUCE_PROCESS_ID_INVALID) return BRUCE_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_holders_lock);
    int slot = device__wake_slot(self);
    if (slot >= 0 || at_ms == 0) {
        /* Kept registered while it only moves: a clock sets it on every redraw. */
        if (slot >= 0) s_wake_times[slot].at_ms = at_ms;
        portEXIT_CRITICAL(&s_holders_lock);
        return BRUCE_OK;
    }
    slot = device__wake_slot(BRUCE_PROCESS_ID_INVALID);
    if (slot >= 0) {
        s_wake_times[slot].process = self;
        s_wake_times[slot].at_ms = at_ms;
    }
    portEXIT_CRITICAL(&s_holders_lock);
    if (slot < 0) return BRUCE_ERR_RESOURCE_LIMIT;
    bruce_resource_id_t resource = process_registry__resource_register(device__wake_cleanup, (void *)(intptr_t)slot);
    if (resource == BRUCE_RESOURCE_ID_INVALID) {
        device__wake_cleanup((void *)(intptr_t)slot);
        return BRUCE_ERR_NO_MEMORY;
    }
    s_wake_times[slot].resource = resource;
    return BRUCE_OK;
}

uint64_t device__next_wake_ms(void) {
    uint64_t soonest = 0;
    portENTER_CRITICAL(&s_holders_lock);
    for (int i = 0; i < DEVICE__WAKE_TIMES; ++i) {
        uint64_t at_ms = s_wake_times[i].process != BRUCE_PROCESS_ID_INVALID ? s_wake_times[i].at_ms : 0;
        if (at_ms != 0 && (soonest == 0 || at_ms < soonest)) soonest = at_ms;
    }
    portEXIT_CRITICAL(&s_holders_lock);
    return soonest;
}

const char *device__awake_reason(void) {
    if (cellular__in_call()) return "call";
    if (audio__file_is_playing()) return "audio";
#if CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
    /* The console would drop; a charger alone sends no USB frames.
     * Plain esp32 has no USB-Serial-JTAG peripheral (no such symbol). */
    if (usb_serial_jtag_is_connected()) return "usb";
#endif
    /* Drive, MTP or HID with a computer on the other end. */
    if (usb__mode() > BRUCE_USB_MODE_HOST && usb__connected()) return "usb";
    return NULL;
}

/* Things that work only with the chip awake, whether the screen is on or not. */
const char *device__chip_reason(void) {
    if (gps__is_on()) return "gps";
    if (cellular__mux_running()) return "mobile data";
    if (wifi__is_ap_running()) return "wifi ap"; /* Clients would wait out every sleep. */
    switch (usb__mode()) {
        case BRUCE_USB_MODE_HOST: return "usb host";
        /* A sleeping chip misses the computer being plugged in. */
        case BRUCE_USB_MODE_DRIVE: return "usb drive";
        case BRUCE_USB_MODE_MTP: return "usb mtp";
        case BRUCE_USB_MODE_HID: return "usb hid";
        default: break;
    }
    return NULL;
}
