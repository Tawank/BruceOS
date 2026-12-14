#include "core_sdk/device.h"
#include "core_sdk/usb.h"

#include "sdkconfig.h"

#include "hal/hal_audio.h"

#if CONFIG_SOC_USB_OTG_SUPPORTED

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/hid/hid_gamepad.h"
#include "core/hid/hid_keyboard.h"
#include "core/pointer/pointer.h"
#include "core/usb/usb_host_internal.h"
#include "core/usb/usb_internal.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "core_sdk/notification.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/hal.h"
#include "hal/hal_charger.h"
#include "hal/hal_usb.h"
#include "usb/usb_helpers.h"

#define USB_HOST__WAIT_MS 15000
#define USB_HOST__STEP_MS 10
#define USB_HOST__CONTROL_MS 500
#define USB_HOST__STACK 4096
/* A device that gives no sensible answer about itself is reset and asked
 * again: so many times, the first time after so long, then twice that... */
#define USB_HOST__RETRIES 3
#define USB_HOST__RETRY_MS 500
/* A failure this long after a retry is another device's, or of another plugging in. */
#define USB_HOST__RETRY_OVER_MS 5000
#define USB_HOST__MAX_DEVICES 4
#define USB_HOST__ADDRESS_COUNT 128
#define USB_HOST__HUB_CLASS 0x09
/* Interfaces taken from one device: a keyboard and mouse combo receiver has
 * one of each, sometimes a third for media keys we don't take. */
#define USB_HOST__MAX_INPUTS 4
/* HID class: boot keyboard and mouse interfaces, SET_PROTOCOL to the boot protocol. */
#define USB_HOST__HID_CLASS 0x03
#define USB_HOST__HID_BOOT 0x01
#define USB_HOST__HID_KEYBOARD 0x01
#define USB_HOST__HID_MOUSE 0x02
#define USB_HOST__HID_SET_PROTOCOL 0x0B
#define USB_HOST__HID_DESCRIPTOR 0x21
#define USB_HOST__HID_REPORT_DESCRIPTOR 0x22
#define USB_HOST__HID_REPORT_DESCRIPTOR_MAX 1024
/* usb_host__input_t.protocol of the others: a HID interface whose report
 * descriptor may tell a gamepad, and Xbox gamepads, which have their own class. */
#define USB_HOST__HID_OTHER 0x10
#define USB_HOST__XBOX_360 0x11
#define USB_HOST__XBOX_ONE 0x12

/* How long stopping waits for the stack to let go of its devices. */
#define USB_HOST__UNINSTALL_MS 1000

struct usb_host__device;

typedef struct {
    hid_gamepad_layout_t layout; /* USB_HOST__HID_OTHER only. */
    hid_gamepad_state_t now, shown;
} usb_host__gamepad_t;

/* One boot keyboard, mouse or gamepad interface and its interrupt IN endpoint. */
typedef struct {
    struct usb_host__device *session;
    uint8_t interface;
    uint8_t protocol; /* USB_HOST__HID_KEYBOARD, _MOUSE, _OTHER or USB_HOST__XBOX_*. */
    uint8_t endpoint;
    uint8_t out_endpoint; /* 0 if it has none. */
    uint16_t size;
    uint16_t report_descriptor; /* Its length. */
    bool claimed;
    usb_transfer_t *in;
    bool in_busy;
    hid_keyboard_t keys;
    usb_host__gamepad_t *gamepad;
} usb_host__input_t;

typedef struct usb_host__device {
    usb_device_handle_t device;
    uint32_t release_id;
    uint8_t address;
    bool gone;
    bool control_done;
    bool ethernet;
    bool serial;
    bool mouse; /* Some input is a mouse: the pointer needs polling. */
    bool gamepad;
    int input_count;
    usb_host__input_t inputs[USB_HOST__MAX_INPUTS];
} usb_host__device_t;

/* What powers the port's 5 V: a charger's OTG boost, or the board's
 * "usb_host" device (its rails, if any). */
typedef struct {
    const hal_device_t *charger;
    const hal_device_t *port;
} usb_host__power_t;

static volatile bruce_usb_host_state_t s_state = BRUCE_USB_HOST_OFF;
static volatile bool s_stop;
static bool s_stays_on; /* This session: usb_host__stays_on(). */
static struct {
    usb_host_client_handle_t client;
    bool pending[USB_HOST__ADDRESS_COUNT];
    bool released[USB_HOST__ADDRESS_COUNT];
    usb_host__device_t devices[USB_HOST__MAX_DEVICES];
} s_host;
static usb_host__power_t s_power;
static portMUX_TYPE s_inventory_lock = portMUX_INITIALIZER_UNLOCKED;
/* The host task owns USB handles. Other tasks exchange snapshots and release IDs here. */
static bruce_usb_host_devices_t s_inventory;
static uint32_t s_requested, s_published, s_release, s_next_device_id;

void usb_host__mark_released(uint8_t address) {
    portENTER_CRITICAL(&s_inventory_lock);
    s_host.released[address] = true;
    portEXIT_CRITICAL(&s_inventory_lock);
}

static bool usb_host__is_released(uint8_t address) {
    portENTER_CRITICAL(&s_inventory_lock);
    bool released = s_host.released[address];
    portEXIT_CRITICAL(&s_inventory_lock);
    return released;
}

uint32_t usb_host__new_release_id(void) {
    if (++s_next_device_id == 0) ++s_next_device_id;
    return s_next_device_id;
}

bruce_result_t usb__host_devices(bruce_usb_host_devices_t *out) {
    if (out == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    portENTER_CRITICAL(&s_inventory_lock);
    uint32_t request = ++s_requested;
    portEXIT_CRITICAL(&s_inventory_lock);
    for (unsigned waited = 0; waited < 500; waited += USB_HOST__STEP_MS) {
        if (s_state == BRUCE_USB_HOST_OFF || s_stop) return BRUCE_ERR_INVALID_STATE;
        portENTER_CRITICAL(&s_inventory_lock);
        bool ready = (int32_t)(s_published - request) >= 0;
        if (ready) memcpy(out, &s_inventory, sizeof(*out));
        portEXIT_CRITICAL(&s_inventory_lock);
        if (ready) return BRUCE_OK;
        vTaskDelay(pdMS_TO_TICKS(USB_HOST__STEP_MS));
    }
    return BRUCE_ERR_TIMEOUT;
}

bool usb__host_devices_changed(const bruce_usb_host_devices_t *snapshot) {
    portENTER_CRITICAL(&s_inventory_lock);
    ++s_requested;
    bool changed = snapshot != NULL && memcmp(snapshot, &s_inventory, sizeof(s_inventory)) != 0;
    portEXIT_CRITICAL(&s_inventory_lock);
    return changed || s_state == BRUCE_USB_HOST_OFF || s_stop;
}

bruce_result_t usb__host_release(uint32_t release_id) {
    if (release_id == 0) return BRUCE_ERR_INVALID_ARGUMENT;
    if (s_state == BRUCE_USB_HOST_OFF || s_stop) return BRUCE_ERR_INVALID_STATE;
    portENTER_CRITICAL(&s_inventory_lock);
    bruce_result_t result = s_release == 0 ? BRUCE_ERR_NOT_FOUND : BRUCE_ERR_BUSY;
    if (result == BRUCE_ERR_NOT_FOUND) {
        for (size_t i = 0; i < s_inventory.count; ++i) {
            if (s_inventory.devices[i].release_id != release_id) continue;
            s_release = release_id;
            result = BRUCE_OK;
            break;
        }
    }
    portEXIT_CRITICAL(&s_inventory_lock);
    return result;
}

static usb_host__power_t usb_host__power_source(void) {
    return (usb_host__power_t){
        .charger = hal_device_first(HAL_CLASS_CHARGER), .port = hal_device_find("usb_host")
    };
}

/* Boards that can't power the port have Host too: a powered hub or a device
 * with its own battery doesn't need them to. */
static bool usb_host__powers_port(const usb_host__power_t *power) { return power->charger != NULL || power->port != NULL; }

bool usb_host__supported(void) { return true; }

/* A port the board powers itself, on a PHY of its own (the P4's high-speed
 * one; the console is elsewhere): nothing to save by stopping, so Host waits
 * for devices for good. A charger's boost drains the battery, and the S3's
 * port is its console's, so those stop once their device is gone. */
bool usb_host__stays_on(void) {
#if CONFIG_SOC_USB_UTMI_PHY_NUM > 0
    usb_host__power_t power = usb_host__power_source();
    return power.charger == NULL && power.port != NULL;
#else
    return false;
#endif
}

/* Never 5 V from a charger against a computer or charger: the chip wouldn't
 * notice them. OTG is the chip's own 5 V already on the port. A board's
 * port is powered however the board wires it. */
static bruce_result_t usb_host__power_on(const usb_host__power_t *power) {
    if (!usb_host__powers_port(power)) return BRUCE_OK;
    if (power->charger == NULL) return hal_device_power(power->port, true);
    bruce_device_power_t input;
    bruce_result_t result = hal_charger_read(power->charger, false, &input);
    if (result != BRUCE_OK) return result;
    if (input.input != BRUCE_POWER_INPUT_NONE && input.input != BRUCE_POWER_INPUT_OTG) return BRUCE_ERR_BUSY;
    return hal_charger_set_otg(power->charger, true);
}

static void usb_host__power_off(const usb_host__power_t *power) {
    if (!usb_host__powers_port(power)) return;
    if (power->charger != NULL) {
        (void)hal_charger_set_otg(power->charger, false);
    } else {
        (void)hal_device_power(power->port, false);
    }
}

void usb_host__step(void) {
    uint32_t flags = 0;
    (void)usb_host_lib_handle_events(pdMS_TO_TICKS(USB_HOST__STEP_MS), &flags);
    (void)usb_host_client_handle_events(s_host.client, pdMS_TO_TICKS(USB_HOST__STEP_MS));
}

static usb_host__device_t *usb_host__find_device(usb_device_handle_t device) {
    for (size_t i = 0; i < USB_HOST__MAX_DEVICES; ++i) {
        if (s_host.devices[i].device == device) return &s_host.devices[i];
    }
    return NULL;
}

static void usb_host__client_event(const usb_host_client_event_msg_t *message, void *arg) {
    (void)arg;
    if (message->event == USB_HOST_CLIENT_EVENT_DEV_GONE) {
        usb_host__device_t *device = usb_host__find_device(message->dev_gone.dev_hdl);
        if (device != NULL) device->gone = true;
    } else if (message->event == USB_HOST_CLIENT_EVENT_NEW_DEV || message->event == USB_HOST_CLIENT_EVENT_DEV_REMOVED) {
        bool attached = message->event == USB_HOST_CLIENT_EVENT_NEW_DEV;
        uint8_t address = attached ? message->new_dev.address : message->dev_removed.address;
        if (!attached) hal_audio_usb_removed(address);
        if (address < USB_HOST__ADDRESS_COUNT) {
            s_host.pending[address] = attached;
            portENTER_CRITICAL(&s_inventory_lock);
            s_host.released[address] = false;
            portEXIT_CRITICAL(&s_inventory_lock);
        }
    }
}

static void usb_host__report(usb_transfer_t *transfer) {
    usb_host__input_t *input = transfer->context;
    input->in_busy = false;
    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED || input->session->gone || s_stop) return;
    const uint8_t *data = transfer->data_buffer;
    int length = transfer->actual_num_bytes;
    if (input->protocol == USB_HOST__HID_KEYBOARD && length >= 8) {
        (void)hid_keyboard__report(&input->keys, data, 8);
    } else if (input->protocol == USB_HOST__HID_MOUSE && length >= 3) {
        /* Boot mouse: buttons, x, y; most add the wheel. */
        pointer__report(data[0], (int8_t)data[1], (int8_t)data[2], length >= 4 ? (int8_t)data[3] : 0);
    } else if (input->gamepad != NULL) {
        usb_host__gamepad_t *pad = input->gamepad;
        bool read = input->protocol == USB_HOST__XBOX_360   ? hid_gamepad__read_xbox360(data, length, &pad->now)
                    : input->protocol == USB_HOST__XBOX_ONE ? hid_gamepad__read_xbox_one(data, length, &pad->now)
                                                            : hid_gamepad__read(&pad->layout, data, length, &pad->now);
        /* Reports come up to 1000 times a second: the sticks wait for usb_host__serve(). */
        if (read) hid_gamepad__inject(&pad->shown, &pad->now, false);
    }
    input->in_busy = usb_host_transfer_submit(transfer) == ESP_OK;
}

static void usb_host__control_done(usb_transfer_t *transfer) {
    ((usb_host__device_t *)transfer->context)->control_done = true;
}

bool usb_host__control(usb_device_handle_t device, uint8_t request_type, uint8_t request, uint16_t value,
                       uint16_t index, void *data, uint16_t length, uint16_t *received) {
    usb_host__device_t *session = usb_host__find_device(device);
    if (received != NULL) *received = 0;
    if (session == NULL || session->gone || s_stop) return false;

    bool in = (request_type & USB_BM_REQUEST_TYPE_DIR_IN) != 0;
    size_t wire_length = length;
    if (in && length != 0) {
        const usb_device_desc_t *descriptor;
        if (usb_host_get_device_descriptor(device, &descriptor) != ESP_OK || descriptor->bMaxPacketSize0 == 0) {
            return false;
        }
        wire_length = usb_round_up_to_mps(length, descriptor->bMaxPacketSize0);
    }
    usb_transfer_t *control = NULL;
    if (usb_host_transfer_alloc(USB_SETUP_PACKET_SIZE + wire_length, 0, &control) != ESP_OK) return false;

    usb_setup_packet_t *setup = (usb_setup_packet_t *)control->data_buffer;
    *setup = (usb_setup_packet_t){
        .bmRequestType = request_type, .bRequest = request, .wValue = value, .wIndex = index, .wLength = length,
    };
    if (!in && length != 0) memcpy(control->data_buffer + USB_SETUP_PACKET_SIZE, data, length);
    control->num_bytes = USB_SETUP_PACKET_SIZE + wire_length;
    control->device_handle = device;
    control->callback = usb_host__control_done;
    control->context = session;
    session->control_done = false;

    bool sent = usb_host_transfer_submit_control(s_host.client, control) == ESP_OK;
    TickType_t start = xTaskGetTickCount();
    while (sent && !session->control_done && !session->gone && !s_stop &&
           xTaskGetTickCount() - start < pdMS_TO_TICKS(USB_HOST__CONTROL_MS)) {
        usb_host__step();
    }
    bool interrupted = sent && !session->control_done;
    if (interrupted) {
        /* EP0 belongs to the USB stack. Power down the host controller's
         * root port to cancel the request before closing its device. */
        if (!session->gone) {
            s_stop = true;
            (void)usb_host_lib_set_root_port_power(false);
        }
        while (!session->control_done) usb_host__step();
    }

    bool ok = sent && !interrupted && control->status == USB_TRANSFER_STATUS_COMPLETED &&
              control->actual_num_bytes >= USB_SETUP_PACKET_SIZE;
    if (ok && in && length != 0) {
        size_t count = control->actual_num_bytes - USB_SETUP_PACKET_SIZE;
        if (count > length) count = length;
        memcpy(data, control->data_buffer + USB_SETUP_PACKET_SIZE, count);
        if (received != NULL) *received = count;
    }
    (void)usb_host_transfer_free(control);
    return ok;
}

/* Boot devices send boot reports only once asked to. One that refuses may
 * still send boot-like reports, so the answer doesn't matter. */
static void usb_host__set_boot_protocol(usb_host__device_t *session, uint8_t interface) {
    (void)usb_host__control(session->device,
                           USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_CLASS |
                               USB_BM_REQUEST_TYPE_RECIP_INTERFACE,
                           USB_HOST__HID_SET_PROTOCOL, 0, interface, NULL, 0, NULL);
}

/* Sends a few bytes to an interrupt OUT endpoint of a claimed interface. */
static void usb_host__send(usb_host__device_t *session, uint8_t endpoint, const void *data, size_t length) {
    usb_transfer_t *out = NULL;
    if (session->gone || s_stop || usb_host_transfer_alloc(length, 0, &out) != ESP_OK) return;
    memcpy(out->data_buffer, data, length);
    out->num_bytes = (int)length;
    out->device_handle = session->device;
    out->bEndpointAddress = endpoint;
    out->callback = usb_host__control_done;
    out->context = session;
    session->control_done = false;
    if (usb_host_transfer_submit(out) == ESP_OK) {
        TickType_t start = xTaskGetTickCount();
        while (!session->control_done && !session->gone &&
               xTaskGetTickCount() - start < pdMS_TO_TICKS(USB_HOST__CONTROL_MS)) {
            usb_host__step();
        }
        if (!session->control_done) {
            (void)usb_host_endpoint_halt(session->device, endpoint);
            (void)usb_host_endpoint_flush(session->device, endpoint);
            while (!session->control_done) usb_host__step();
        }
    }
    (void)usb_host_transfer_free(out);
}

/* usb_host__input_t.protocol for an interface; 0 for one Host mode has no use for. */
static uint8_t usb_host__input_protocol(const usb_intf_desc_t *interface) {
    if (interface->bInterfaceClass == USB_HOST__HID_CLASS) {
        bool boot = interface->bInterfaceSubClass == USB_HOST__HID_BOOT;
        if (boot && (interface->bInterfaceProtocol == USB_HOST__HID_KEYBOARD ||
                     interface->bInterfaceProtocol == USB_HOST__HID_MOUSE)) {
            return interface->bInterfaceProtocol;
        }
        return USB_HOST__HID_OTHER;
    }
    if (interface->bInterfaceClass != 0xFF) return 0;
    if (interface->bInterfaceSubClass == 0x5D && interface->bInterfaceProtocol == 0x01) return USB_HOST__XBOX_360;
    /* Its other interfaces are for audio and accessories. */
    if (interface->bInterfaceSubClass == 0x47 && interface->bInterfaceProtocol == 0xD0 &&
        interface->bInterfaceNumber == 0) {
        return USB_HOST__XBOX_ONE;
    }
    return 0;
}

/* How long the interface's report descriptor is, from the HID descriptor that follows it. */
static uint16_t usb_host__report_descriptor_length(const usb_intf_desc_t *interface, uint16_t total, int offset) {
    const usb_standard_desc_t *next = (const usb_standard_desc_t *)interface;
    while ((next = usb_parse_next_descriptor(next, total, &offset)) != NULL &&
           next->bDescriptorType != USB_B_DESCRIPTOR_TYPE_INTERFACE) {
        const uint8_t *bytes = (const uint8_t *)next;
        if (next->bDescriptorType == USB_HOST__HID_DESCRIPTOR && next->bLength >= 9 &&
            bytes[6] == USB_HOST__HID_REPORT_DESCRIPTOR) {
            return (uint16_t)(bytes[7] | bytes[8] << 8);
        }
    }
    return 0;
}

/* What the last HID interface that was no gamepad says it is: its report
 * descriptor (the first 250 bytes or so), or what went wrong before that. Enough to add support by. */
static struct {
    uint8_t address;
    char *text; /* BRUCE_USB_HOST_DETAIL_MAX + 1, kept once allocated: the inventory points here. */
} s_unsupported;

static void usb_host__note_unsupported(uint8_t address, const usb_host__input_t *input, const uint8_t *descriptor,
                                       size_t received) {
    const size_t size = BRUCE_USB_HOST_DETAIL_MAX + 1;
    if (s_unsupported.text == NULL) s_unsupported.text = malloc(size);
    char *text = s_unsupported.text;
    if (text == NULL) return;
    s_unsupported.address = address;
    int used = snprintf(text, size, "Interface %u, %u/%u bytes:", (unsigned)input->interface, (unsigned)received,
                        (unsigned)input->report_descriptor);
    for (size_t i = 0; i < received && used + 3 < (int)size; ++i) {
        used += snprintf(&text[used], size - used, " %02x", descriptor[i]);
    }
}

/* Sets up input->gamepad; false if the interface is no gamepad after all. */
static bool usb_host__find_gamepad(usb_host__device_t *session, usb_host__input_t *input) {
    usb_host__gamepad_t *gamepad = calloc(1, sizeof(*gamepad));
    if (gamepad == NULL) return false;
    bool found = input->protocol != USB_HOST__HID_OTHER;
    uint16_t length = input->report_descriptor, received = 0;
    uint8_t *descriptor = NULL;
    if (!found && length > 0 && length <= USB_HOST__HID_REPORT_DESCRIPTOR_MAX) {
        descriptor = malloc(length);
        found = descriptor != NULL &&
                usb_host__control(session->device,
                                  USB_BM_REQUEST_TYPE_DIR_IN | USB_BM_REQUEST_TYPE_TYPE_STANDARD |
                                      USB_BM_REQUEST_TYPE_RECIP_INTERFACE,
                                  USB_B_REQUEST_GET_DESCRIPTOR, USB_HOST__HID_REPORT_DESCRIPTOR << 8,
                                  input->interface, descriptor, length, &received) &&
                hid_gamepad__parse(&gamepad->layout, descriptor, received);
    }
    if (!found) usb_host__note_unsupported(session->address, input, descriptor, received);
    free(descriptor);
    if (found) input->gamepad = gamepad;
    else free(gamepad);
    return found;
}

/* Every boot keyboard and mouse interface of the device (a combo receiver has
 * both), and those that may be a gamepad, with the interrupt IN endpoint, into
 * session->inputs. */
static void usb_host__find_inputs(usb_host__device_t *session, const usb_config_desc_t *config) {
    int offset = 0;
    const usb_standard_desc_t *descriptor = (const usb_standard_desc_t *)config;
    while (session->input_count < USB_HOST__MAX_INPUTS &&
           (descriptor = usb_parse_next_descriptor_of_type(descriptor, config->wTotalLength,
                                                           USB_B_DESCRIPTOR_TYPE_INTERFACE, &offset)) != NULL) {
        const usb_intf_desc_t *interface = (const usb_intf_desc_t *)descriptor;
        /* Alternate settings repeat an interface; only setting 0 is used. */
        uint8_t protocol = usb_host__input_protocol(interface);
        if (interface->bAlternateSetting != 0 || protocol == 0) continue;
        usb_host__input_t found = {
            .session = session,
            .interface = interface->bInterfaceNumber,
            .protocol = protocol,
            .report_descriptor = usb_host__report_descriptor_length(interface, config->wTotalLength, offset),
        };
        for (int i = 0; i < interface->bNumEndpoints; ++i) {
            int endpoint_offset = offset;
            const usb_ep_desc_t *endpoint =
                usb_parse_endpoint_descriptor_by_index(interface, i, config->wTotalLength, &endpoint_offset);
            if (endpoint == NULL || USB_EP_DESC_GET_XFERTYPE(endpoint) != USB_TRANSFER_TYPE_INTR) continue;
            if (!USB_EP_DESC_GET_EP_DIR(endpoint)) {
                found.out_endpoint = endpoint->bEndpointAddress;
            } else if (found.endpoint == 0) {
                found.endpoint = endpoint->bEndpointAddress;
                found.size = USB_EP_DESC_GET_MPS(endpoint);
            }
        }
        if (found.endpoint != 0) session->inputs[session->input_count++] = found;
    }
}

static void usb_host__notify(const char *title, const char *text) {
    (void)notification__post(
        &(bruce_notification_t){.icon = "usb", .title = title, .text = text, .duration_ms = 4000}
    );
}

/* Why a device could not be identified. ESP-IDF tells only its log, whose
 * console is off in Host mode, then leaves the port disabled with the device
 * in none of its lists. The host task alone uses all of this. */
static struct {
    TaskHandle_t task;
    vprintf_like_t log; /* The one before. */
    uint16_t vid, pid;
    char cause[64];
    char text[BRUCE_NOTIFICATION_TEXT_MAX]; /* What failed; empty if nothing. */
    TickType_t failed_at, retried_at;
    uint8_t retries;
    bool port_off; /* For a retry. */
} s_unidentified;

static int usb_host__log(const char *format, va_list arguments) {
    if (xTaskGetCurrentTaskHandle() == s_unidentified.task) {
        char line[128];
        va_list copy;
        va_copy(copy, arguments);
        (void)vsnprintf(line, sizeof(line), format, copy);
        va_end(copy);
        static const char tag[] = " ENUM: ";
        char *message = line[0] == 'E' ? strstr(line, tag) : NULL;
        if (message != NULL) {
            message += sizeof(tag) - 1;
            message[strcspn(message, "\r\n")] = '\0';
            char *failed = strstr(message, " FAILED");
            if (failed == NULL) {
                strlcpy(s_unidentified.cause, message, sizeof(s_unidentified.cause));
            } else {
                *failed = '\0';
                /* The IDs are known from the configuration's stages on. */
                char id[12] = "";
                if (strstr(message, "CONFIG") != NULL) {
                    snprintf(id, sizeof(id), "%04x:%04x ", s_unidentified.vid, s_unidentified.pid);
                }
                /* Some causes end with the stage themselves. */
                char *again = strstr(s_unidentified.cause, message);
                if (again != NULL && again - s_unidentified.cause > 2) again[-2] = '\0';
                snprintf(s_unidentified.text, sizeof(s_unidentified.text), "%s%s: %s", id, message,
                         s_unidentified.cause);
                s_unidentified.cause[0] = '\0';
                s_unidentified.failed_at = xTaskGetTickCount();
                if (s_unidentified.failed_at - s_unidentified.retried_at > pdMS_TO_TICKS(USB_HOST__RETRY_OVER_MS)) {
                    s_unidentified.retries = 0;
                }
            }
        }
    }
    return s_unidentified.log(format, arguments);
}

#if CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
static bool usb_host__enum_filter(const usb_device_desc_t *device, uint8_t *configuration) {
    s_unidentified.vid = device->idVendor;
    s_unidentified.pid = device->idProduct;
    return usb_ethernet__enum_filter(device, configuration);
}
#endif

/* hal_usb_host_refusals() up to here is notified or ignored. */
static unsigned s_refusals;

bool usb_host__out_of_channels(void) { return hal_usb_host_refusals() != s_refusals; }

void usb_host__ignore_refusals(unsigned before) { s_refusals += hal_usb_host_refusals() - before; }

/* One message for all that can run out of them: drivers here, in other tasks
 * (audio, serial) and in ESP-IDF, for a new device's control channel. */
static void usb_host__notify_refusals(void) {
    unsigned refusals = hal_usb_host_refusals();
    if (refusals == s_refusals) return;
    s_refusals = refusals;
    hal_usb_channels_t channels = hal_usb_host_channels();
    char text[BRUCE_NOTIFICATION_TEXT_MAX];
    snprintf(text, sizeof(text), "%u/%u in use, a device needs more: unplug or release another",
             (unsigned)channels.used, (unsigned)channels.total);
    usb_host__notify("Not enough USB channels", text);
}

/* What a device is, for the user: the most telling class among its
 * interfaces, as the USB-IF assigns them. */
static const char s_serial_kind[] = "Serial adapter";
static const char s_ethernet_kind[] = "Ethernet adapter";
static const char s_gamepad_kind[] = "Gamepad";
static const char s_hid_kind[] = "HID device (not supported)";

static const char *usb_host__kind(const usb_device_desc_t *device, const usb_config_desc_t *config) {
    if (usb_ethernet__is_adapter(device, config)) return s_ethernet_kind;
    bool keyboard = false, mouse = false, hid = false, drive = false, serial = false, audio = false,
         hub = device != NULL && device->bDeviceClass == USB_HOST__HUB_CLASS, vendor = false;
    if (config != NULL) {
        int offset = 0;
        const usb_standard_desc_t *descriptor = (const usb_standard_desc_t *)config;
        while ((descriptor = usb_parse_next_descriptor_of_type(descriptor, config->wTotalLength,
                                                               USB_B_DESCRIPTOR_TYPE_INTERFACE, &offset)) != NULL) {
            const usb_intf_desc_t *interface = (const usb_intf_desc_t *)descriptor;
            if (usb_host__input_protocol(interface) >= USB_HOST__XBOX_360) return s_gamepad_kind;
            switch (interface->bInterfaceClass) {
                case 0x01: audio = true; break;
                case 0x02:
                case 0x0A: serial = true; break;
                case USB_HOST__HID_CLASS:
                    hid = true;
                    if (interface->bInterfaceSubClass == USB_HOST__HID_BOOT) {
                        keyboard |= interface->bInterfaceProtocol == USB_HOST__HID_KEYBOARD;
                        mouse |= interface->bInterfaceProtocol == USB_HOST__HID_MOUSE;
                    }
                    break;
                case 0x08: drive = true; break;
                case USB_HOST__HUB_CLASS: hub = true; break;
                case 0xFF: vendor = true; break;
                default: break;
            }
        }
    }
    /* The serial chips' vendors: WCH (CH34x), Silicon Labs (CP210x), FTDI. */
    uint16_t vid = device != NULL ? device->idVendor : 0;
    if (vendor && (vid == 0x1A86 || vid == 0x10C4 || vid == 0x0403)) serial = true;
    if (drive) return "USB drive";
    if (keyboard && mouse) return "Keyboard and mouse";
    if (keyboard) return "Keyboard";
    if (mouse) return "Mouse";
    if (serial) return s_serial_kind;
    if (hub) return "USB hub";
    if (audio) return "Audio device";
    if (hid) return s_hid_kind;
    return "Unsupported device";
}

static void usb_host__close_input(usb_host__device_t *session, usb_host__input_t *input) {
    if (input->in != NULL) {
        if (input->in_busy) {
            (void)usb_host_endpoint_halt(session->device, input->endpoint);
            (void)usb_host_endpoint_flush(session->device, input->endpoint);
            for (int waited = 0; input->in_busy && waited < USB_HOST__CONTROL_MS; waited += 2 * USB_HOST__STEP_MS) {
                usb_host__step();
            }
        }
        if (!input->in_busy) (void)usb_host_transfer_free(input->in);
        input->in = NULL;
    }
    if (input->claimed) (void)usb_host_interface_release(s_host.client, session->device, input->interface);
    input->claimed = false;
    if (input->protocol == USB_HOST__HID_KEYBOARD) hid_keyboard__release_all(&input->keys);
    if (input->gamepad != NULL) {
        hid_gamepad__inject(&input->gamepad->shown, &(const hid_gamepad_state_t){0}, true);
        free(input->gamepad);
        input->gamepad = NULL;
    }
    input->protocol = 0;
}

static void usb_host__close(usb_host__device_t *session) {
    if (session->device == NULL) return;
    if (session->ethernet) usb_ethernet__close();
    for (int i = 0; i < session->input_count; ++i) usb_host__close_input(session, &session->inputs[i]);
    (void)usb_host_device_close(s_host.client, session->device);
    if (session->mouse) pointer__end();
    memset(session, 0, sizeof(*session));
}

/* Claims the interface and starts its reports; false leaves it for closing. */
static bool usb_host__start_input(usb_host__device_t *session, usb_host__input_t *input) {
    if (input->protocol >= USB_HOST__HID_OTHER && !usb_host__find_gamepad(session, input)) return false;
    unsigned refusals = hal_usb_host_refusals();
    esp_err_t err = usb_host_interface_claim(s_host.client, session->device, input->interface, 0);
    if (err == ESP_ERR_NOT_SUPPORTED && usb_ethernet__pause_notifications()) {
        err = usb_host_interface_claim(s_host.client, session->device, input->interface, 0);
        if (err == ESP_OK) usb_host__ignore_refusals(refusals);
        else usb_ethernet__resume_notifications();
    }
    input->claimed = err == ESP_OK;
    if (!input->claimed) return false;
    if (input->protocol < USB_HOST__HID_OTHER) usb_host__set_boot_protocol(session, input->interface);
    if (session->gone || s_stop) return false;
    if (usb_host_transfer_alloc(input->size, 0, &input->in) != ESP_OK) return false;
    input->in->num_bytes = input->size;
    input->in->device_handle = session->device;
    input->in->bEndpointAddress = input->endpoint;
    input->in->callback = usb_host__report;
    input->in->context = input;
    input->in_busy = usb_host_transfer_submit(input->in) == ESP_OK;
    if (input->in_busy && input->protocol == USB_HOST__XBOX_ONE && input->out_endpoint != 0) {
        /* It sends nothing until it is switched on. */
        static const uint8_t power_on[] = {0x05, 0x20, 0x00, 0x01, 0x00};
        usb_host__send(session, input->out_endpoint, power_on, sizeof(power_on));
    }
    return input->in_busy;
}

/* Keeps an Ethernet adapter or a device with keyboard, mouse or gamepad interfaces. */
static void usb_host__open(usb_host__device_t *session, uint8_t address) {
    if (usb_host_device_open(s_host.client, address, &session->device) != ESP_OK) return;
    session->address = address;
    const usb_config_desc_t *config = NULL;
    if (usb_host_get_active_config_descriptor(session->device, &config) == ESP_OK) {
        usb_host__find_inputs(session, config);
        hal_audio_usb_discover(address, config);
    }
    const usb_device_desc_t *descriptor = NULL;
    if (usb_host_get_device_descriptor(session->device, &descriptor) != ESP_OK) descriptor = NULL;
    const char *kind = usb_host__kind(descriptor, config);
    bool ethernet = kind == s_ethernet_kind;
    session->serial = kind == s_serial_kind;
    if (session->serial) (void)usb_ethernet__pause_notifications();
    session->ethernet = usb_ethernet__open(s_host.client, session->device, descriptor, config);
    bool claimed = session->ethernet;
    for (int i = 0; i < session->input_count; ++i) {
        usb_host__input_t *input = &session->inputs[i];
        if (usb_host__start_input(session, input)) {
            claimed = true;
            if (input->protocol == USB_HOST__HID_MOUSE) session->mouse = true;
            if (input->gamepad != NULL) session->gamepad = true;
        } else {
            usb_host__close_input(session, input);
        }
    }
    if (claimed && !session->serial) session->release_id = usb_host__new_release_id();
    /* Known only now: its own descriptor told. */
    if (session->gamepad) kind = s_gamepad_kind;
    char identified[BRUCE_NOTIFICATION_TEXT_MAX];
    if (descriptor != NULL) {
        snprintf(identified, sizeof(identified), "%s (%04x:%04x)", kind, descriptor->idVendor, descriptor->idProduct);
        kind = identified;
    }
    bool usable = claimed || session->serial;
    if (!usable) usb_host__close(session);
    /* Keep any Ethernet setup message visible, and leave the rest to usb_host__notify_refusals(). */
    if (!usable && (ethernet || usb_host__out_of_channels())) return;
    hal_usb_channels_t channels = hal_usb_host_channels();
    char title[BRUCE_NOTIFICATION_TITLE_MAX];
    snprintf(title, sizeof(title), "USB connected (%u/%u)", (unsigned)channels.used, (unsigned)channels.total);
    usb_host__notify(title, kind);
}

/* ESP-IDF claims hubs internally and omits them from the client events.
 * The address list still includes them while they are attached. */
static bool usb_host__waiting_device_present(void) {
    uint8_t addresses[USB_HOST__ADDRESS_COUNT - 1];
    int count = 0;
    (void)usb_host_device_addr_list_fill(sizeof(addresses), addresses, &count);
    for (int i = 0; i < count; ++i) {
        if (usb_host__is_released(addresses[i])) return true;
        usb_device_handle_t device;
        if (usb_host_device_open(s_host.client, addresses[i], &device) != ESP_OK) continue;
        const usb_device_desc_t *descriptor = NULL;
        (void)usb_host_get_device_descriptor(device, &descriptor);
        bool hub = descriptor != NULL && descriptor->bDeviceClass == USB_HOST__HUB_CLASS;
        (void)usb_host_device_close(s_host.client, device);
        if (hub) return true;
    }
    return false;
}

static void usb_host__publish_inventory(uint32_t request) {
    uint8_t addresses[BRUCE_USB_HOST_DEVICE_LIMIT];
    int count = 0;
    (void)usb_host_device_addr_list_fill(sizeof(addresses), addresses, &count);
    hal_usb_channels_t channels = hal_usb_host_channels();
    bruce_usb_host_devices_t snapshot;
    /* Inventory comparisons include padding and unused rows. */
    memset(&snapshot, 0, sizeof(snapshot));
    snapshot.channels_used = channels.used;
    snapshot.channels_total = channels.total;
    for (int i = 0; i < count; ++i) {
        usb_device_handle_t device = NULL;
        uint32_t release_id = usb_drive__release_id(addresses[i]);
        bool gamepad = false;
        for (size_t slot = 0; slot < USB_HOST__MAX_DEVICES; ++slot) {
            const usb_host__device_t *session = &s_host.devices[slot];
            if (session->address != addresses[i]) continue;
            device = session->device;
            gamepad = session->gamepad;
            if (!session->gone && release_id == 0) release_id = session->release_id;
            break;
        }
        bool temporary = device == NULL;
        if (temporary && usb_host_device_open(s_host.client, addresses[i], &device) != ESP_OK) continue;
        const usb_device_desc_t *descriptor = NULL;
        const usb_config_desc_t *config = NULL;
        if (usb_host_get_device_descriptor(device, &descriptor) == ESP_OK) {
            (void)usb_host_get_active_config_descriptor(device, &config);
            bruce_usb_host_device_t *entry = &snapshot.devices[snapshot.count++];
            entry->kind = gamepad ? s_gamepad_kind : usb_host__kind(descriptor, config);
            entry->release_id = release_id;
            entry->channels_used = hal_usb_host_device_channels(addresses[i]);
            entry->released = release_id == 0 && usb_host__is_released(addresses[i]);
            entry->vid = descriptor->idVendor;
            entry->pid = descriptor->idProduct;
            entry->address = addresses[i];
            if (entry->kind == s_hid_kind && s_unsupported.address == addresses[i]) entry->detail = s_unsupported.text;
        }
        if (temporary) (void)usb_host_device_close(s_host.client, device);
    }
    portENTER_CRITICAL(&s_inventory_lock);
    memcpy(&s_inventory, &snapshot, sizeof(s_inventory));
    s_published = request;
    portEXIT_CRITICAL(&s_inventory_lock);
}

/* Asks a device that could not be identified again, as computers do: some
 * aren't ready when they are first asked. ESP-IDF tries once and leaves the
 * port disabled; turning the port (not its 5 V) off and on finds the device
 * anew and resets it. That is for all on the port, so one behind a hub isn't
 * asked again. Notifies once it gives up. True while it is at it. */
static bool usb_host__retry(void) {
    if (s_unidentified.port_off) {
        /* Only when the library is through with the failed device, whose control channel is the last thing to go. */
        if (hal_usb_host_channels().used > 0 || usb_host_lib_set_root_port_power(true) != ESP_OK) return false;
        s_unidentified.port_off = false;
        s_unidentified.retried_at = xTaskGetTickCount();
        return true;
    }
    if (s_unidentified.text[0] == '\0') return false;
    uint8_t address;
    int others = 0;
    (void)usb_host_device_addr_list_fill(1, &address, &others);
    /* With no channel in use it has left by itself. */
    if (s_unidentified.retries < USB_HOST__RETRIES && others == 0 && hal_usb_host_channels().used > 0) {
        TickType_t wait = pdMS_TO_TICKS(USB_HOST__RETRY_MS << s_unidentified.retries);
        if (xTaskGetTickCount() - s_unidentified.failed_at < wait) return true;
        if (usb_host_lib_set_root_port_power(false) == ESP_OK) {
            ++s_unidentified.retries;
            s_unidentified.port_off = true;
            s_unidentified.text[0] = '\0';
            return true;
        }
    }
    usb_host__notify("USB device not identified", s_unidentified.text);
    s_unidentified.text[0] = '\0';
    s_unidentified.retries = 0;
    return false;
}

static void usb_host__serve(void) {
    const TickType_t wait = pdMS_TO_TICKS(USB_HOST__WAIT_MS);
    TickType_t deadline = xTaskGetTickCount() + wait;
    while (!s_stop) {
        usb_host__step();
        if (usb_host__retry()) deadline = xTaskGetTickCount() + wait;
        usb_drive__poll();

        portENTER_CRITICAL(&s_inventory_lock);
        uint32_t request = s_requested;
        bool refresh = request != s_published;
        uint32_t release = s_release;
        s_release = 0;
        portEXIT_CRITICAL(&s_inventory_lock);
        bool ejected = release != 0 && usb_drive__release(release);
        bool removed = false;
        for (size_t i = 0; i < USB_HOST__MAX_DEVICES; ++i) {
            usb_host__device_t *device = &s_host.devices[i];
            bool releasing = release != 0 && device->release_id == release;
            if (releasing && !device->gone) usb_host__mark_released(device->address);
            if (device->gone || releasing) {
                usb_host__close(device);
                removed = true;
            }
        }
        if (removed) usb_host__notify("USB device removed", NULL);
        for (unsigned address = 1; address < USB_HOST__ADDRESS_COUNT && !s_stop; ++address) {
            if (!s_host.pending[address]) continue;
            usb_host__device_t *slot = usb_host__find_device(NULL);
            if (slot == NULL) break;
            s_host.pending[address] = false;
            usb_host__open(slot, address);
        }
        usb_host__notify_refusals();
        bool connected = false;
        bool has_mouse = false;
        bool serial = false;
        for (size_t i = 0; i < USB_HOST__MAX_DEVICES; ++i) {
            const usb_host__device_t *device = &s_host.devices[i];
            if (device->gone) continue;
            connected |= device->device != NULL;
            has_mouse |= device->mouse;
            serial |= device->serial;
            if (device->ethernet) usb_ethernet__poll();
            for (int input = 0; device->gamepad && input < device->input_count; ++input) {
                usb_host__gamepad_t *gamepad = device->inputs[input].gamepad;
                if (gamepad != NULL) hid_gamepad__inject(&gamepad->shown, &gamepad->now, true);
            }
        }
        if (serial) (void)usb_ethernet__pause_notifications();
        else if (removed || ejected) usb_ethernet__resume_notifications();
        if (has_mouse) pointer__poll();
        connected |= hal_audio_usb_present();
        s_state = connected ? BRUCE_USB_HOST_CONNECTED : BRUCE_USB_HOST_WAITING;
        if (refresh || release != 0) usb_host__publish_inventory(request);

        bool keep = s_stays_on || connected || usb_serial__holds_host() || usb_drive__holds_host();
        TickType_t now = xTaskGetTickCount();
        if (keep || refresh || removed || ejected) {
            /* An open discovery screen keeps polling. A hub can also briefly
             * disappear and enumerate again during insertion. */
            deadline = now + wait;
        } else if ((int32_t)(now - deadline) >= 0) {
            if (!usb_host__waiting_device_present()) {
                s_stop = true;
                usb_host__notify("USB host off", "Nothing usable was plugged in");
                break;
            }
            deadline = now + wait;
        }
    }
}

/* Takes the stack down once its clients are gone. The library refuses while
 * it has unhandled events, and the last client leaving always raises one, so
 * handle them even with no device to free. While it stays installed the
 * console can't have the port back, nor can Host start again. */
static bool usb_host__uninstall(void) {
    bool freeing = usb_host_device_free_all() == ESP_ERR_NOT_FINISHED;
    for (int waited = 0; waited < USB_HOST__UNINSTALL_MS; waited += USB_HOST__STEP_MS) {
        uint32_t flags = 0;
        (void)usb_host_lib_handle_events(pdMS_TO_TICKS(USB_HOST__STEP_MS), &flags);
        if (flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE) freeing = false;
        if (!freeing && usb_host_uninstall() == ESP_OK) return true;
    }
    return false;
}

/* The stack and its client are up (device__usb_host_start()); this serves
 * the session and takes them down. */
static void usb_host__task(void *context) {
    const usb_host__power_t *power = context;
    memset(&s_unidentified, 0, sizeof(s_unidentified));
    s_unidentified.task = xTaskGetCurrentTaskHandle();
    /* Another task may log as soon as the hook is in: pass it on from the start. */
    s_unidentified.log = vprintf;
    s_unidentified.log = esp_log_set_vprintf(usb_host__log);
    hal_audio_usb_start();
    usb_drive__host_started();
    usb_host__serve();
    while (!hal_audio_usb_stop()) usb_host__step();
    usb_drive__host_stopping();
    usb_serial__host_stopping();
    for (size_t i = 0; i < USB_HOST__MAX_DEVICES; ++i) usb_host__close(&s_host.devices[i]);
    (void)usb_host_client_deregister(s_host.client);
    if (!usb_host__uninstall()) usb_host__notify("USB host did not stop", "Restart to use the USB port again");
    (void)esp_log_set_vprintf(s_unidentified.log);
    usb__console_attach();
    usb_host__power_off(power);
    s_state = BRUCE_USB_HOST_OFF;
    vTaskDelete(NULL);
}

bruce_result_t device__usb_host_start(void) {
    if (!usb_host__supported()) return BRUCE_ERR_UNSUPPORTED;
    if (s_state != BRUCE_USB_HOST_OFF) return BRUCE_OK;
    /* A device mode holds the port; core/usb/usb.c switches between them. */
    if (usb__mode() != BRUCE_USB_MODE_CONSOLE) return BRUCE_ERR_BUSY;
    usb_host__power_t *power = &s_power;
    *power = usb_host__power_source();
    s_stays_on = usb_host__stays_on();
    bruce_result_t result = usb_host__power_on(power);
    if (result == BRUCE_ERR_BUSY) usb_host__notify("USB host not started", "Unplug the computer or charger first");
    else if (result != BRUCE_OK) usb_host__notify("USB host not started", "Could not power the port");
    if (result != BRUCE_OK) return result;
    /* The stack comes up here, so a failure reaches the caller (the console,
     * where its log goes, is off meanwhile). */
    memset(&s_host, 0, sizeof(s_host));
    usb__console_detach();
    /* Any low or medium level: level 1 alone runs out once the board's other
     * drivers (RMT for the LEDs, GPIO interrupts) have taken their lines.
     * Peripheral 0, the default: the S3's only OTG, the P4's high-speed one
     * (the port the device modes use too). */
    const usb_host_config_t host_config = {
        .intr_flags = ESP_INTR_FLAG_LOWMED,
#if (CONFIG_IDF_TARGET_ESP32S2 || CONFIG_IDF_TARGET_ESP32S3) && !CONFIG_BRUCE_QEMU_TEST_MODE
        /* Only 200 of the full-speed controller's 256 FIFO words are usable;
         * a larger total fails every port reset. The default split caps
         * periodic OUT packets at 128 bytes, and 48 kHz 16-bit stereo needs
         * 192. This allows 384 there, 128 on bulk OUT and 280 on IN. */
        .fifo_settings_custom = {.nptx_fifo_lines = 32, .ptx_fifo_lines = 96, .rx_fifo_lines = 72},
#endif
#if CONFIG_BRUCE_USB_HOST_FULL_SPEED_ONLY
        .fsls_only = true,
#endif
#if CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
        .enum_filter_cb = usb_host__enum_filter,
#endif
    };
    const char *step = "install";
    esp_err_t err = usb_host_install(&host_config);
    if (err == ESP_OK) {
        const usb_host_client_config_t client_config = {
            .max_num_event_msg = 16,
            .flags.notify_dev_removed = true,
            .async = {.client_event_callback = usb_host__client_event},
        };
        step = "client";
        err = usb_host_client_register(&client_config, &s_host.client);
        if (err != ESP_OK) (void)usb_host_uninstall();
    }
    if (err != ESP_OK) {
        usb__console_attach();
        usb_host__power_off(power);
        char text[BRUCE_NOTIFICATION_TEXT_MAX];
        snprintf(text, sizeof(text), "%s: %s", step, esp_err_to_name(err));
        usb_host__notify("USB host failed", text);
        return err == ESP_ERR_NO_MEM ? BRUCE_ERR_NO_MEMORY : err == ESP_ERR_INVALID_STATE ? BRUCE_ERR_INVALID_STATE : BRUCE_ERR_IO;
    }
    s_stop = false;
    s_state = BRUCE_USB_HOST_WAITING;
    if (xTaskCreate(usb_host__task, "usb_host", USB_HOST__STACK, power, 5, NULL) != pdPASS) {
        (void)usb_host_client_deregister(s_host.client);
        (void)usb_host__uninstall();
        usb__console_attach();
        usb_host__power_off(power);
        s_state = BRUCE_USB_HOST_OFF;
        return BRUCE_ERR_NO_MEMORY;
    }
    /* Where Host is on for good (the P4) there's nothing to tell at boot. */
    if (!s_stays_on) {
        usb_host__notify("USB host on", usb_host__powers_port(power) ? "Plug a device in within 15 s"
                                                                     : "No 5 V here: use a powered hub or device");
    }
    return BRUCE_OK;
}

bruce_result_t device__usb_host_stop(void) {
    if (s_state != BRUCE_USB_HOST_OFF) s_stop = true;
    return BRUCE_OK;
}

bruce_usb_host_state_t device__usb_host_state(void) { return s_state; }

#else

bruce_result_t usb__host_devices(bruce_usb_host_devices_t *out) {
    (void)out;
    return BRUCE_ERR_UNSUPPORTED;
}

bool usb__host_devices_changed(const bruce_usb_host_devices_t *snapshot) {
    (void)snapshot;
    return false;
}

bruce_result_t usb__host_release(uint32_t release_id) {
    (void)release_id;
    return BRUCE_ERR_UNSUPPORTED;
}

bool usb_host__supported(void) { return false; }

bool usb_host__stays_on(void) { return false; }

bruce_result_t device__usb_host_start(void) { return BRUCE_ERR_UNSUPPORTED; }

bruce_result_t device__usb_host_stop(void) { return BRUCE_OK; }

bruce_usb_host_state_t device__usb_host_state(void) { return BRUCE_USB_HOST_OFF; }

#endif
