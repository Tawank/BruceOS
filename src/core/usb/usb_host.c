#include "core_sdk/device.h"

#include "sdkconfig.h"

#if CONFIG_SOC_USB_OTG_SUPPORTED

#include <stdio.h>
#include <string.h>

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
#include "usb/usb_helpers.h"

#define USB_HOST__WAIT_MS 15000
#define USB_HOST__STEP_MS 10
#define USB_HOST__CONTROL_MS 500
#define USB_HOST__STACK 4096
/* Interfaces taken from one device: a keyboard and mouse combo receiver has
 * one of each, sometimes a third for media keys we don't take. */
#define USB_HOST__MAX_INPUTS 4
/* HID class: boot keyboard and mouse interfaces, SET_PROTOCOL to the boot protocol. */
#define USB_HOST__HID_CLASS 0x03
#define USB_HOST__HID_BOOT 0x01
#define USB_HOST__HID_KEYBOARD 0x01
#define USB_HOST__HID_MOUSE 0x02
#define USB_HOST__HID_SET_PROTOCOL 0x0B
#define TAG "bruce_usb_host"

struct usb_host__session;

/* One boot keyboard or mouse interface and its interrupt IN endpoint. */
typedef struct {
    struct usb_host__session *session;
    uint8_t interface;
    uint8_t protocol; /* USB_HOST__HID_KEYBOARD or USB_HOST__HID_MOUSE. */
    uint8_t endpoint;
    uint16_t size;
    bool claimed;
    usb_transfer_t *in;
    volatile bool in_busy;
    hid_keyboard_t keys;
} usb_host__input_t;

typedef struct usb_host__session {
    usb_host_client_handle_t client;
    usb_device_handle_t device;
    uint8_t new_address; /* 0: none waiting to be opened. */
    bool gone;
    bool control_done;
    bool ethernet;
    bool mouse; /* Some input is a mouse: the pointer needs polling. */
    int input_count;
    usb_host__input_t inputs[USB_HOST__MAX_INPUTS];
} usb_host__session_t;

/* What powers the port's 5 V: a charger's OTG boost, or the board's
 * "usb_host" device (its rails, if any). */
typedef struct {
    const hal_device_t *charger;
    const hal_device_t *port;
} usb_host__power_t;

static volatile bruce_usb_host_state_t s_state = BRUCE_USB_HOST_OFF;
static volatile bool s_stop;
static bool s_stays_on; /* This session: usb_host__stays_on(). */
static usb_host__session_t s_session;
static usb_host__power_t s_power;

static usb_host__power_t usb_host__power_source(void) {
    return (usb_host__power_t){
        .charger = hal_device_first(HAL_CLASS_CHARGER), .port = hal_device_find("usb_host")
    };
}

bool usb_host__supported(void) {
    usb_host__power_t power = usb_host__power_source();
    return power.charger != NULL || power.port != NULL;
}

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
    if (power->charger == NULL) return hal_device_power(power->port, true);
    bruce_device_power_t input;
    bruce_result_t result = hal_charger_read(power->charger, false, &input);
    if (result != BRUCE_OK) return result;
    if (input.input != BRUCE_POWER_INPUT_NONE && input.input != BRUCE_POWER_INPUT_OTG) return BRUCE_ERR_BUSY;
    return hal_charger_set_otg(power->charger, true);
}

static void usb_host__power_off(const usb_host__power_t *power) {
    if (power->charger != NULL) {
        (void)hal_charger_set_otg(power->charger, false);
    } else {
        (void)hal_device_power(power->port, false);
    }
}

static void usb_host__pump(usb_host__session_t *session) {
    uint32_t flags = 0;
    (void)usb_host_lib_handle_events(pdMS_TO_TICKS(USB_HOST__STEP_MS), &flags);
    (void)usb_host_client_handle_events(session->client, pdMS_TO_TICKS(USB_HOST__STEP_MS));
}

static void usb_host__client_event(const usb_host_client_event_msg_t *message, void *arg) {
    usb_host__session_t *session = arg;
    if (message->event == USB_HOST_CLIENT_EVENT_NEW_DEV && session->device == NULL) {
        session->new_address = message->new_dev.address;
    } else if (message->event == USB_HOST_CLIENT_EVENT_DEV_GONE && message->dev_gone.dev_hdl == session->device) {
        session->gone = true;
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
    }
    input->in_busy = usb_host_transfer_submit(transfer) == ESP_OK;
}

void usb_host__step(void) {
    usb_host__pump(&s_session);
}

static void usb_host__control_done(usb_transfer_t *transfer) {
    ((usb_host__session_t *)transfer->context)->control_done = true;
}

bool usb_host__control(usb_device_handle_t device, uint8_t request_type, uint8_t request, uint16_t value,
                       uint16_t index, void *data, uint16_t length, uint16_t *received) {
    usb_host__session_t *session = &s_session;
    if (received != NULL) *received = 0;
    if (session->gone || s_stop) return false;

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

    bool sent = usb_host_transfer_submit_control(session->client, control) == ESP_OK;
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
            ESP_LOGW(TAG, "control request interrupted, stopping USB host");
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
static void usb_host__set_boot_protocol(usb_host__session_t *session, uint8_t interface) {
    (void)usb_host__control(session->device,
                           USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_CLASS |
                               USB_BM_REQUEST_TYPE_RECIP_INTERFACE,
                           USB_HOST__HID_SET_PROTOCOL, 0, interface, NULL, 0, NULL);
}

/* Every boot keyboard and mouse interface of the device (a combo receiver has
 * both) with its interrupt IN endpoint, into session->inputs. */
static void usb_host__find_inputs(usb_host__session_t *session, const usb_config_desc_t *config) {
    int offset = 0;
    const usb_standard_desc_t *descriptor = (const usb_standard_desc_t *)config;
    while (session->input_count < USB_HOST__MAX_INPUTS &&
           (descriptor = usb_parse_next_descriptor_of_type(descriptor, config->wTotalLength,
                                                           USB_B_DESCRIPTOR_TYPE_INTERFACE, &offset)) != NULL) {
        const usb_intf_desc_t *interface = (const usb_intf_desc_t *)descriptor;
        /* Alternate settings repeat an interface; only setting 0 is used. */
        if (interface->bAlternateSetting != 0 || interface->bInterfaceClass != USB_HOST__HID_CLASS ||
            interface->bInterfaceSubClass != USB_HOST__HID_BOOT ||
            (interface->bInterfaceProtocol != USB_HOST__HID_KEYBOARD &&
             interface->bInterfaceProtocol != USB_HOST__HID_MOUSE)) {
            continue;
        }
        for (int i = 0; i < interface->bNumEndpoints; ++i) {
            int endpoint_offset = offset;
            const usb_ep_desc_t *endpoint =
                usb_parse_endpoint_descriptor_by_index(interface, i, config->wTotalLength, &endpoint_offset);
            if (endpoint != NULL && USB_EP_DESC_GET_EP_DIR(endpoint) &&
                USB_EP_DESC_GET_XFERTYPE(endpoint) == USB_TRANSFER_TYPE_INTR) {
                usb_host__input_t *input = &session->inputs[session->input_count++];
                memset(input, 0, sizeof(*input));
                input->session = session;
                input->interface = interface->bInterfaceNumber;
                input->protocol = interface->bInterfaceProtocol;
                input->endpoint = endpoint->bEndpointAddress;
                input->size = USB_EP_DESC_GET_MPS(endpoint);
                break;
            }
        }
    }
}

static void usb_host__notify(const char *title, const char *text) {
    (void)notification__post(
        &(bruce_notification_t){.icon = "usb", .title = title, .text = text, .duration_ms = 4000}
    );
}

/* What a device is, for the user: the most telling class among its
 * interfaces, as the USB-IF assigns them. */
static const char *usb_host__kind(const usb_device_desc_t *device, const usb_config_desc_t *config) {
    if (usb_ethernet__is_adapter(device, config)) return "Ethernet adapter";
    bool keyboard = false, mouse = false, hid = false, drive = false, serial = false, audio = false,
         hub = device != NULL && device->bDeviceClass == 0x09, vendor = false;
    if (config != NULL) {
        int offset = 0;
        const usb_standard_desc_t *descriptor = (const usb_standard_desc_t *)config;
        while ((descriptor = usb_parse_next_descriptor_of_type(descriptor, config->wTotalLength,
                                                               USB_B_DESCRIPTOR_TYPE_INTERFACE, &offset)) != NULL) {
            const usb_intf_desc_t *interface = (const usb_intf_desc_t *)descriptor;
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
                case 0x09: hub = true; break;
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
    if (serial) return "Serial adapter";
    if (hub) return "USB hub";
    if (audio) return "Audio device";
    if (hid) return "HID device (not supported)";
    return "Unsupported device";
}

static void usb_host__close_input(usb_host__session_t *session, usb_host__input_t *input) {
    if (input->in != NULL) {
        if (input->in_busy) {
            (void)usb_host_endpoint_halt(session->device, input->endpoint);
            (void)usb_host_endpoint_flush(session->device, input->endpoint);
            for (int waited = 0; input->in_busy && waited < USB_HOST__CONTROL_MS; waited += 2 * USB_HOST__STEP_MS) {
                usb_host__pump(session);
            }
            (void)usb_host_endpoint_clear(session->device, input->endpoint);
        }
        if (!input->in_busy) (void)usb_host_transfer_free(input->in);
        input->in = NULL;
    }
    if (input->claimed) (void)usb_host_interface_release(session->client, session->device, input->interface);
    input->claimed = false;
    if (input->protocol == USB_HOST__HID_KEYBOARD) hid_keyboard__release_all(&input->keys);
}

static void usb_host__close(usb_host__session_t *session) {
    if (session->device == NULL) return;
    if (session->ethernet) {
        usb_ethernet__close();
        session->ethernet = false;
    }
    for (int i = 0; i < session->input_count; ++i) usb_host__close_input(session, &session->inputs[i]);
    (void)usb_host_device_close(session->client, session->device);
    session->device = NULL;
    if (session->mouse) pointer__end();
    session->mouse = false;
    session->input_count = 0;
}

/* Claims the interface and starts its reports; false leaves it for closing. */
static bool usb_host__start_input(usb_host__session_t *session, usb_host__input_t *input) {
    input->claimed = usb_host_interface_claim(session->client, session->device, input->interface, 0) == ESP_OK;
    if (!input->claimed) return false;
    usb_host__set_boot_protocol(session, input->interface);
    if (session->gone || s_stop) return false;
    if (usb_host_transfer_alloc(input->size, 0, &input->in) != ESP_OK) {
        input->in = NULL;
        return false;
    }
    input->in->num_bytes = input->size;
    input->in->device_handle = session->device;
    input->in->bEndpointAddress = input->endpoint;
    input->in->callback = usb_host__report;
    input->in->context = input;
    input->in_busy = usb_host_transfer_submit(input->in) == ESP_OK;
    return input->in_busy;
}

/* Keeps an Ethernet adapter or a device with boot keyboard/mouse interfaces. */
static void usb_host__open(usb_host__session_t *session, uint8_t address) {
    if (usb_host_device_open(session->client, address, &session->device) != ESP_OK) {
        session->device = NULL;
        usb_host__notify("USB device connected", "Could not read it");
        return;
    }
    session->input_count = 0;
    const usb_config_desc_t *config = NULL;
    if (usb_host_get_active_config_descriptor(session->device, &config) == ESP_OK) {
        usb_host__find_inputs(session, config);
    }
    const usb_device_desc_t *descriptor = NULL;
    if (usb_host_get_device_descriptor(session->device, &descriptor) != ESP_OK) descriptor = NULL;
    const char *kind = usb_host__kind(descriptor, config);
    char text[BRUCE_NOTIFICATION_TEXT_MAX];
    if (descriptor != NULL) {
        snprintf(text, sizeof(text), "%s (%04x:%04x)", kind, descriptor->idVendor, descriptor->idProduct);
    } else {
        snprintf(text, sizeof(text), "%s", kind);
    }
    ESP_LOGI(TAG, "device at %u: %s", address, text);
    usb_host__notify("USB device connected", text);
    session->ethernet = usb_ethernet__open(session->client, session->device, descriptor, config);
    int started = 0;
    for (int i = 0; i < session->input_count; ++i) {
        usb_host__input_t *input = &session->inputs[i];
        if (usb_host__start_input(session, input)) {
            ++started;
            if (input->protocol == USB_HOST__HID_MOUSE) session->mouse = true;
        } else {
            usb_host__close_input(session, input);
            input->protocol = 0; /* Closed: no reports, nothing to release again. */
        }
    }
    if (started == 0 && !session->ethernet) {
        usb_host__close(session);
        return;
    }
    s_state = BRUCE_USB_HOST_CONNECTED;
}

/* Until the device is unplugged, none comes within USB_HOST__WAIT_MS, or a
 * stop; with s_stays_on, until a stop, taking each device plugged in.
 * Boot keyboards and mice (also both on one combo receiver) are the
 * session's devices; pendrives and serial adapters have drivers of their own. */
static void usb_host__serve(usb_host__session_t *session) {
    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(USB_HOST__WAIT_MS);
    while (!s_stop) {
        /* A serial adapter or pendrive isn't the session's device: Host waits on for it. */
        bool keep = s_stays_on || usb_serial__holds_host() || usb_drive__holds_host();
        if (session->gone) {
            usb_host__notify("USB device removed", NULL);
            if (!keep) break;
            usb_host__close(session);
            session->gone = false;
            s_state = BRUCE_USB_HOST_WAITING;
        }
        usb_host__pump(session);
        usb_drive__poll();
        if (session->ethernet && !session->gone) usb_ethernet__poll();
        if (session->mouse) pointer__poll();
        if (session->new_address != 0) {
            uint8_t address = session->new_address;
            session->new_address = 0;
            usb_host__open(session, address);
        }
        if (!keep && session->device == NULL && (int32_t)(xTaskGetTickCount() - deadline) >= 0) {
            usb_host__notify("USB host off", "Nothing usable was plugged in");
            break;
        }
    }
}

/* The stack and its client are up (device__usb_host_start()); this serves
 * the session and takes them down. */
static void usb_host__task(void *context) {
    const usb_host__power_t *power = context;
    usb_host__session_t *session = &s_session;
    usb_drive__host_started();
    usb_host__serve(session);
    usb_drive__host_stopping();
    usb_serial__host_stopping();
    usb_host__close(session);
    (void)usb_host_client_deregister(session->client);
    if (usb_host_device_free_all() == ESP_ERR_NOT_FINISHED) {
        for (int waited = 0; waited < 1000; waited += USB_HOST__STEP_MS) {
            uint32_t flags = 0;
            (void)usb_host_lib_handle_events(pdMS_TO_TICKS(USB_HOST__STEP_MS), &flags);
            if (flags & USB_HOST_LIB_EVENT_FLAGS_ALL_FREE) break;
        }
    }
    (void)usb_host_uninstall();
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
    usb_host__session_t *session = &s_session;
    memset(session, 0, sizeof(*session));
    usb__console_detach();
    /* Any low or medium level: level 1 alone runs out once the board's other
     * drivers (RMT for the LEDs, GPIO interrupts) have taken their lines.
     * Peripheral 0, the default: the S3's only OTG, the P4's high-speed one
     * (the port the device modes use too). */
    const usb_host_config_t host_config = {
        .intr_flags = ESP_INTR_FLAG_LOWMED,
#if CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
        .enum_filter_cb = usb_ethernet__enum_filter,
#endif
    };
    const char *step = "install";
    esp_err_t err = usb_host_install(&host_config);
    if (err == ESP_OK) {
        const usb_host_client_config_t client_config = {
            .max_num_event_msg = 4,
            .async = {.client_event_callback = usb_host__client_event, .callback_arg = session},
        };
        step = "client";
        err = usb_host_client_register(&client_config, &session->client);
        if (err != ESP_OK) (void)usb_host_uninstall();
    }
    if (err != ESP_OK) {
        usb__console_attach();
        usb_host__power_off(power);
        ESP_LOGW(TAG, "USB host could not start (%s): %s", step, esp_err_to_name(err));
        char text[BRUCE_NOTIFICATION_TEXT_MAX];
        snprintf(text, sizeof(text), "%s: %s", step, esp_err_to_name(err));
        (void)notification__post(
            &(bruce_notification_t){.icon = "usb", .title = "USB host failed", .text = text, .duration_ms = 8000}
        );
        return err == ESP_ERR_NO_MEM ? BRUCE_ERR_NO_MEMORY : err == ESP_ERR_INVALID_STATE ? BRUCE_ERR_INVALID_STATE : BRUCE_ERR_IO;
    }
    s_stop = false;
    s_state = BRUCE_USB_HOST_WAITING;
    if (xTaskCreate(usb_host__task, "usb_host", USB_HOST__STACK, power, 5, NULL) != pdPASS) {
        (void)usb_host_client_deregister(session->client);
        (void)usb_host_uninstall();
        usb__console_attach();
        usb_host__power_off(power);
        s_state = BRUCE_USB_HOST_OFF;
        return BRUCE_ERR_NO_MEMORY;
    }
    /* Where Host is on for good (the P4) there's nothing to tell at boot. */
    if (!s_stays_on) usb_host__notify("USB host on", "Plug a device in within 15 s");
    return BRUCE_OK;
}

bruce_result_t device__usb_host_stop(void) {
    if (s_state != BRUCE_USB_HOST_OFF) s_stop = true;
    return BRUCE_OK;
}

bruce_usb_host_state_t device__usb_host_state(void) { return s_state; }

#else

bool usb_host__supported(void) { return false; }

bool usb_host__stays_on(void) { return false; }

bruce_result_t device__usb_host_start(void) { return BRUCE_ERR_UNSUPPORTED; }

bruce_result_t device__usb_host_stop(void) { return BRUCE_OK; }

bruce_usb_host_state_t device__usb_host_state(void) { return BRUCE_USB_HOST_OFF; }

#endif
