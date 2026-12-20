#include "sdkconfig.h"

#if CONFIG_SOC_USB_OTG_SUPPORTED

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/clock/clock.h"
#include "core/network/ethernet.h"
#include "core/network/ethernet_bridge.h"
#include "core/network/network.h"
#include "core/usb/usb_host_internal.h"
#include "core_sdk/notification.h"
#include "core_sdk/status_icon.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/hal_usb.h"
#include "usb/usb_helpers.h"

/* CDC (USB-IF "Communications Class Subclass Specification for Ethernet
 * Control Model Devices", ECM 1.2, and "... for Network Control Model
 * Devices", NCM 1.0: what Android's USB tethering is on many phones). */
#define USB_ETHERNET__CDC_CLASS 0x02
#define USB_ETHERNET__ECM_SUBCLASS 0x06
#define USB_ETHERNET__NCM_SUBCLASS 0x0D
#define USB_ETHERNET__DATA_CLASS 0x0A
#define USB_ETHERNET__CS_INTERFACE 0x24
#define USB_ETHERNET__UNION_FUNCTIONAL 0x06
#define USB_ETHERNET__ETHERNET_FUNCTIONAL 0x0F
#define USB_ETHERNET__NCM_FUNCTIONAL 0x1A
#define USB_ETHERNET__SET_PACKET_FILTER 0x43
#define USB_ETHERNET__NETWORK_CONNECTION 0x00
#define USB_ETHERNET__NOTIFICATION_REQUEST_TYPE 0xA1
/* Packet filter: directed, broadcast and all multicast frames; promiscuous
 * as well when the adapter's own address is unknown (we use one of ours). */
#define USB_ETHERNET__FILTER 0x0E
#define USB_ETHERNET__FILTER_PROMISCUOUS 0x01
/* A whole frame without its FCS (1514 bytes) in one transfer, rounded up to
 * the bulk packet size at both speeds (64, 512). */
#define USB_ETHERNET__FRAME 1536
#define USB_ETHERNET__MIN_FRAME 14
#define USB_ETHERNET__RX 4
#define USB_ETHERNET__TX 4
/* Adapters that never report the cable are taken as connected by then. */
#define USB_ETHERNET__LINK_GUESS_MS 3000
/* Above Wi-Fi's station (100): a cable is the better route. */
#define USB_ETHERNET__ROUTE_PRIO 128
#define USB_ETHERNET__DESCRIPTOR_MAX 512
#define USB_ETHERNET__LEARNED 4
#define USB_ETHERNET__STATUS_ICON_KEY "core.usb_ethernet"

/* NCM: frames travel in NTBs (transfer blocks), 16-bit format, no CRC. */
#define USB_ETHERNET__GET_NTB_PARAMETERS 0x80
#define USB_ETHERNET__SET_NTB_INPUT_SIZE 0x86
#define USB_ETHERNET__NCM_NTB_PARAMETERS_SIZE 28
/* bmNetworkCapabilities: SET_NTB_INPUT_SIZE takes 8 bytes, not 4. */
#define USB_ETHERNET__NCM_CAP_NTB_INPUT_8 0x20
#define USB_ETHERNET__NTH16_SIGNATURE 0x484D434Eu /* "NCMH" */
#define USB_ETHERNET__NDP16_NO_CRC 0x304D434Eu    /* "NCM0" */
#define USB_ETHERNET__NTH16_SIZE 12
/* One datagram entry, then the zero entry that ends the list. */
#define USB_ETHERNET__NDP16_SIZE 16
/* The smallest NTB a device must accept both ways: one whole frame fits. */
#define USB_ETHERNET__NTB 2048

static const char *const TAG = "usb_ethernet";

/* Realtek RTL8152/8153/8156 adapters, as Linux's r8152 lists them: vendor
 * mode in their first configuration, ECM in another (the second, mostly). */
static const struct {
    uint16_t vendor, product;
} s_realtek[] = {
    {0x0BDA, 0x8050}, {0x0BDA, 0x8053}, {0x0BDA, 0x8152}, {0x0BDA, 0x8153}, {0x0BDA, 0x8155},
    {0x0BDA, 0x8156}, {0x0BDA, 0x8157}, {0x0BDA, 0x815A}, /* Realtek */
    {0x045E, 0x07AB}, {0x045E, 0x07C6}, {0x045E, 0x0927}, {0x045E, 0x0C5E}, /* Microsoft */
    {0x04E8, 0xA101},                                                       /* Samsung */
    {0x17EF, 0x304F}, {0x17EF, 0x3054}, {0x17EF, 0x3062}, {0x17EF, 0x3069}, {0x17EF, 0x3082},
    {0x17EF, 0x3098}, {0x17EF, 0x7205}, {0x17EF, 0x720C}, {0x17EF, 0x7214}, {0x17EF, 0x721E},
    {0x17EF, 0xA359}, {0x17EF, 0xA387}, /* Lenovo */
    {0x13B1, 0x0041},                   /* Linksys */
    {0x0955, 0x09FF},                   /* NVIDIA */
    {0x2357, 0x0601}, {0x2357, 0x0602}, /* TP-Link: UE300, UE305 */
    {0x2001, 0xB301},                   /* D-Link */
    {0x413C, 0xB097},                   /* Dell */
    {0x0B05, 0x1976},                   /* ASUS */
    {0x20F4, 0xE02B}, {0x20F4, 0xE02C}, /* TRENDnet */
};

/* Where an ECM function lives in a configuration. */
typedef struct {
    uint8_t control_interface;
    uint8_t data_interface;
    uint8_t data_alternate;
    uint8_t notify_endpoint; /* 0: none. */
    uint16_t notify_size;
    uint8_t in_endpoint;
    uint8_t out_endpoint;
    uint8_t mac_string; /* iMACAddress; 0: none. */
    bool ncm;
    uint8_t ncm_capabilities; /* NCM functional descriptor's bmNetworkCapabilities. */
} usb_ethernet__layout_t;

static struct {
    usb_host_client_handle_t client;
    usb_device_handle_t device;
    usb_ethernet__layout_t layout;
    bool control_claimed;
    bool data_claimed;
    bool promiscuous;
    /* Transfers go on being submitted: cleared first when closing. */
    bool running; /* Writes and lwIP reads take s_tx_lock. */
    usb_transfer_t *notify;
    bool notify_busy;
    usb_transfer_t *rx[USB_ETHERNET__RX];
    bool rx_busy[USB_ETHERNET__RX];
    /* tx_busy is shared with lwIP's thread, which transmits: s_tx_lock. */
    usb_transfer_t *tx[USB_ETHERNET__TX];
    bool tx_busy[USB_ETHERNET__TX];
    esp_netif_t *netif;
    /* From the adapter: -1 not told yet, 0 no cable, 1 cable. */
    int link;
    bool link_up; /* As the interface was told. */
    TickType_t opened;
    uint32_t address; /* Last one told to the user. */
    uint8_t mac[6];
    /* NCM: how the device wants the NTBs we send laid out. */
    uint16_t ntb_out_max;
    uint16_t ndp_out_alignment;
    uint16_t out_divisor;
    uint16_t out_remainder;
    uint16_t tx_sequence; /* lwIP's thread only. */
} s_eth;

/* The Ethernet stack's RX pbufs hold a reference to this netif until the
 * last consumer frees them. Keep one netif and stop it between adapters. */
static esp_netif_t *s_netif;
static portMUX_TYPE s_tx_lock = portMUX_INITIALIZER_UNLOCKED;
/* ECM configurations found in adapters started in another: picked at their
 * next enumeration. */
static struct {
    uint16_t vendor, product;
    uint8_t configuration;
} s_learned[USB_ETHERNET__LEARNED];
static int s_learned_next;

static void usb_ethernet__notify(const char *title, const char *text) {
    (void)notification__post(
        &(bruce_notification_t){.icon = "usb", .title = title, .text = text, .duration_ms = 4000}
    );
}

static bool usb_ethernet__realtek(const usb_device_desc_t *device) {
    for (size_t i = 0; i < sizeof(s_realtek) / sizeof(s_realtek[0]); ++i) {
        if (s_realtek[i].vendor == device->idVendor && s_realtek[i].product == device->idProduct) return true;
    }
    return false;
}

bool usb_ethernet__enum_filter(const usb_device_desc_t *device, uint8_t *configuration) {
    for (int i = 0; i < USB_ETHERNET__LEARNED; ++i) {
        if (s_learned[i].configuration != 0 && s_learned[i].vendor == device->idVendor &&
            s_learned[i].product == device->idProduct) {
            *configuration = s_learned[i].configuration;
            return true;
        }
    }
    if (device->bNumConfigurations >= 2 && usb_ethernet__realtek(device)) *configuration = 2;
    return true;
}

/* The ECM or NCM function of a configuration: a CDC ECM or NCM interface,
 * then a data interface with a setting that has both bulk endpoints. */
static bool usb_ethernet__parse(const usb_config_desc_t *config, uint16_t total, usb_ethernet__layout_t *layout) {
    memset(layout, 0, sizeof(*layout));
    if (total < sizeof(*config) || config->bLength < sizeof(*config)) return false;
    bool control = false, data = false, in_control = false, in_data = false;
    int data_interface = -1;
    int offset = 0;
    const usb_standard_desc_t *descriptor = (const usb_standard_desc_t *)config;
    while ((descriptor = usb_parse_next_descriptor(descriptor, total, &offset)) != NULL) {
        if (descriptor->bLength < sizeof(*descriptor) || descriptor->bLength > total - offset) return false;
        const uint8_t *bytes = (const uint8_t *)descriptor;
        if (descriptor->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            if (descriptor->bLength < sizeof(usb_intf_desc_t)) return false;
            const usb_intf_desc_t *interface = (const usb_intf_desc_t *)descriptor;
            in_control = !control && interface->bInterfaceClass == USB_ETHERNET__CDC_CLASS &&
                         (interface->bInterfaceSubClass == USB_ETHERNET__ECM_SUBCLASS ||
                          interface->bInterfaceSubClass == USB_ETHERNET__NCM_SUBCLASS) &&
                         interface->bAlternateSetting == 0;
            if (in_control) {
                control = true;
                layout->control_interface = interface->bInterfaceNumber;
                layout->ncm = interface->bInterfaceSubClass == USB_ETHERNET__NCM_SUBCLASS;
            }
            in_data = control && !data && interface->bInterfaceClass == USB_ETHERNET__DATA_CLASS &&
                      interface->bNumEndpoints >= 2 &&
                      (data_interface < 0 || data_interface == interface->bInterfaceNumber);
            if (in_data) {
                layout->data_interface = interface->bInterfaceNumber;
                layout->data_alternate = interface->bAlternateSetting;
                layout->in_endpoint = layout->out_endpoint = 0;
            }
        } else if (descriptor->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            if (descriptor->bLength < sizeof(usb_ep_desc_t)) return false;
            const usb_ep_desc_t *endpoint = (const usb_ep_desc_t *)descriptor;
            if (USB_EP_DESC_GET_MPS(endpoint) == 0) return false;
            int type = USB_EP_DESC_GET_XFERTYPE(endpoint);
            bool in = USB_EP_DESC_GET_EP_DIR(endpoint);
            if (in_control && type == USB_TRANSFER_TYPE_INTR && in && layout->notify_endpoint == 0) {
                layout->notify_endpoint = endpoint->bEndpointAddress;
                layout->notify_size = USB_EP_DESC_GET_MPS(endpoint);
            } else if (in_data && type == USB_TRANSFER_TYPE_BULK) {
                if (in) layout->in_endpoint = endpoint->bEndpointAddress;
                else layout->out_endpoint = endpoint->bEndpointAddress;
                data = layout->in_endpoint != 0 && layout->out_endpoint != 0;
            }
        } else if (in_control && descriptor->bDescriptorType == USB_ETHERNET__CS_INTERFACE) {
            if (descriptor->bLength >= 4 && bytes[2] == USB_ETHERNET__ETHERNET_FUNCTIONAL) {
                layout->mac_string = bytes[3];
            } else if (descriptor->bLength >= 6 && bytes[2] == USB_ETHERNET__NCM_FUNCTIONAL) {
                layout->ncm_capabilities = bytes[5];
            } else if (descriptor->bLength >= 5 && bytes[2] == USB_ETHERNET__UNION_FUNCTIONAL &&
                       bytes[3] == layout->control_interface) {
                data_interface = bytes[4];
            }
        }
    }
    return control && data;
}

bool usb_ethernet__is_adapter(const usb_device_desc_t *device, const usb_config_desc_t *config) {
    if (device != NULL && usb_ethernet__realtek(device)) return true;
    if (config == NULL) return false;
    int offset = 0;
    const usb_standard_desc_t *descriptor = (const usb_standard_desc_t *)config;
    while ((descriptor = usb_parse_next_descriptor_of_type(descriptor, config->wTotalLength,
                                                           USB_B_DESCRIPTOR_TYPE_INTERFACE, &offset)) != NULL) {
        const usb_intf_desc_t *interface = (const usb_intf_desc_t *)descriptor;
        if (interface->bInterfaceClass == USB_ETHERNET__CDC_CLASS &&
            (interface->bInterfaceSubClass == USB_ETHERNET__ECM_SUBCLASS ||
             interface->bInterfaceSubClass == USB_ETHERNET__NCM_SUBCLASS)) {
            return true;
        }
    }
    return false;
}

/* The adapter's address, from its iMACAddress string: twelve hex digits. */
static bool usb_ethernet__read_mac(uint8_t index, uint8_t mac[6]) {
    uint8_t string[64];
    uint16_t received = 0;
    if (index == 0 || !usb_host__control(s_eth.device, USB_BM_REQUEST_TYPE_DIR_IN, USB_B_REQUEST_GET_DESCRIPTOR,
                                         (USB_B_DESCRIPTOR_TYPE_STRING << 8) | index, 0x0409, string, sizeof(string),
                                         &received) ||
        received < 2 + 12 * 2 || string[0] != 2 + 12 * 2 || string[1] != USB_B_DESCRIPTOR_TYPE_STRING) {
        return false;
    }
    for (int i = 0; i < 12; ++i) {
        char c = (char)string[2 + 2 * i];
        int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (digit < 0 || string[3 + 2 * i] != 0) return false;
        mac[i / 2] = (uint8_t)(i % 2 == 0 ? digit << 4 : mac[i / 2] | digit);
    }
    return (mac[0] & 0x01) == 0 && memcmp(mac, (uint8_t[6]){0}, 6) != 0;
}

#if CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
/* Configuration `value`'s descriptor, read with control transfers (the
 * library's own call waits on this very task); NULL, or to free(). */
static usb_config_desc_t *usb_ethernet__read_config(uint8_t value, uint16_t *total) {
    usb_config_desc_t *config = malloc(USB_ETHERNET__DESCRIPTOR_MAX);
    uint16_t received = 0;
    uint16_t wanted = sizeof(usb_config_desc_t);
    for (int pass = 0; config != NULL && pass < 2; ++pass) {
        if (!usb_host__control(s_eth.device, USB_BM_REQUEST_TYPE_DIR_IN, USB_B_REQUEST_GET_DESCRIPTOR,
                               (USB_B_DESCRIPTOR_TYPE_CONFIGURATION << 8) | (value - 1), 0, config, wanted, &received) ||
            received < sizeof(usb_config_desc_t)) {
            free(config);
            return NULL;
        }
        wanted = config->wTotalLength < USB_ETHERNET__DESCRIPTOR_MAX ? config->wTotalLength : USB_ETHERNET__DESCRIPTOR_MAX;
    }
    if (config != NULL) *total = received;
    return config;
}

/* An adapter started in a mode we can't drive: looks for its ECM
 * configuration, for the next time it's plugged in. */
static void usb_ethernet__learn(const usb_device_desc_t *descriptor, const usb_config_desc_t *active) {
    for (unsigned value = 1; value <= descriptor->bNumConfigurations; ++value) {
        uint16_t total = 0;
        usb_config_desc_t *config = usb_ethernet__read_config(value, &total);
        usb_ethernet__layout_t layout;
        bool ecm = config != NULL && (active == NULL || config->bConfigurationValue != active->bConfigurationValue) &&
                   usb_ethernet__parse(config, total, &layout);
        free(config);
        if (ecm) {
            s_learned[s_learned_next].vendor = descriptor->idVendor;
            s_learned[s_learned_next].product = descriptor->idProduct;
            s_learned[s_learned_next].configuration = value;
            s_learned_next = (s_learned_next + 1) % USB_ETHERNET__LEARNED;
            ESP_LOGI(TAG, "%04x:%04x has ECM or NCM in configuration %u", descriptor->idVendor, descriptor->idProduct,
                     value);
            usb_ethernet__notify("Ethernet adapter", "Unplug it and plug it back in");
            return;
        }
    }
    usb_ethernet__notify("Ethernet adapter", "No usable CDC-ECM or NCM configuration");
}
#endif

/* ---- Transfers: callbacks run in the USB host task ---- */

static void usb_ethernet__notified(usb_transfer_t *transfer) {
    s_eth.notify_busy = false;
    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) return;
    const uint8_t *data = transfer->data_buffer;
    if (transfer->actual_num_bytes >= 8 && data[0] == USB_ETHERNET__NOTIFICATION_REQUEST_TYPE &&
        data[1] == USB_ETHERNET__NETWORK_CONNECTION && data[4] == s_eth.layout.control_interface &&
        data[5] == 0 && data[6] == 0 && data[7] == 0) {
        s_eth.link = data[2] != 0;
    }
}

static uint16_t usb_ethernet__le16(const uint8_t *bytes) { return (uint16_t)(bytes[0] | bytes[1] << 8); }

static uint32_t usb_ethernet__le32(const uint8_t *bytes) {
    return (uint32_t)usb_ethernet__le16(bytes) | (uint32_t)usb_ethernet__le16(bytes + 2) << 16;
}

static void usb_ethernet__put16(uint8_t *bytes, uint16_t value) {
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
}

/* lwIP keeps the frame until it's done with it, then frees it through
 * usb_ethernet__free_rx(); the transfer goes straight back. */
static void usb_ethernet__deliver(const uint8_t *data, int length) {
    if (length < USB_ETHERNET__MIN_FRAME || length > USB_ETHERNET__FRAME) return;
    void *frame = malloc(length);
    if (frame == NULL) return;
    memcpy(frame, data, length);
    (void)ethernet_bridge__receive(s_eth.netif, BRUCE_NETIF_USB_ETHERNET, frame, length);
}

/* An NTB16: its header, then a chain of datagram pointer tables (NDPs),
 * each listing datagrams by offset and length, up to a zero entry. */
static void usb_ethernet__deliver_ntb(const uint8_t *ntb, int length) {
    if (length < USB_ETHERNET__NTH16_SIZE || usb_ethernet__le32(ntb) != USB_ETHERNET__NTH16_SIGNATURE) return;
    int block = usb_ethernet__le16(ntb + 8);
    if (block != 0 && block < length) length = block;
    int ndp = usb_ethernet__le16(ntb + 10);
    for (int tables = 0; ndp != 0 && tables < 8; ++tables) {
        if (ndp % 4 != 0 || ndp < USB_ETHERNET__NTH16_SIZE || ndp + 8 > length) return;
        if (usb_ethernet__le32(ntb + ndp) != USB_ETHERNET__NDP16_NO_CRC) return;
        int end = ndp + usb_ethernet__le16(ntb + ndp + 4);
        if (end > length) end = length;
        for (int entry = ndp + 8; entry + 4 <= end; entry += 4) {
            int index = usb_ethernet__le16(ntb + entry);
            int size = usb_ethernet__le16(ntb + entry + 2);
            if (index == 0 || size == 0) break;
            if (index + size <= length) usb_ethernet__deliver(ntb + index, size);
        }
        ndp = usb_ethernet__le16(ntb + ndp + 6);
    }
}

static void usb_ethernet__received(usb_transfer_t *transfer) {
    int slot = (int)(intptr_t)transfer->context;
    s_eth.rx_busy[slot] = false;
    if (transfer->status != USB_TRANSFER_STATUS_COMPLETED) return;
    if (s_eth.running && s_eth.link_up) {
        if (s_eth.layout.ncm) {
            usb_ethernet__deliver_ntb(transfer->data_buffer, transfer->actual_num_bytes);
        } else {
            usb_ethernet__deliver(transfer->data_buffer, transfer->actual_num_bytes);
        }
    }
    if (s_eth.running) s_eth.rx_busy[slot] = usb_host_transfer_submit(transfer) == ESP_OK;
}

static void usb_ethernet__sent(usb_transfer_t *transfer) {
    int slot = (int)(intptr_t)transfer->context;
    portENTER_CRITICAL(&s_tx_lock);
    s_eth.tx_busy[slot] = false;
    portEXIT_CRITICAL(&s_tx_lock);
}

/* ---- The network interface: lwIP's thread transmits ---- */

static esp_err_t usb_ethernet__transmit(void *handle, void *buffer, size_t length) {
    (void)handle;
    if (length < USB_ETHERNET__MIN_FRAME || length > USB_ETHERNET__FRAME) return ESP_ERR_INVALID_SIZE;
    int slot = -1;
    portENTER_CRITICAL(&s_tx_lock);
    for (int i = 0; s_eth.running && i < USB_ETHERNET__TX && slot < 0; ++i) {
        if (!s_eth.tx_busy[i]) {
            s_eth.tx_busy[i] = true;
            slot = i;
        }
    }
    portEXIT_CRITICAL(&s_tx_lock);
    if (slot < 0) return ESP_ERR_NO_MEM; /* All in flight: lwIP drops it, as a full queue would. */
    usb_transfer_t *transfer = s_eth.tx[slot];
    if (s_eth.layout.ncm) {
        /* One datagram per NTB: header, NDP, then the frame where the
         * device wants datagrams to start. */
        uint8_t *ntb = transfer->data_buffer;
        int ndp = (USB_ETHERNET__NTH16_SIZE + s_eth.ndp_out_alignment - 1) / s_eth.ndp_out_alignment *
                  s_eth.ndp_out_alignment;
        int offset = ndp + USB_ETHERNET__NDP16_SIZE;
        offset += (s_eth.out_remainder - offset % s_eth.out_divisor + s_eth.out_divisor) % s_eth.out_divisor;
        int total = offset + (int)length;
        if (total > s_eth.ntb_out_max) {
            portENTER_CRITICAL(&s_tx_lock);
            s_eth.tx_busy[slot] = false;
            portEXIT_CRITICAL(&s_tx_lock);
            return ESP_ERR_INVALID_SIZE;
        }
        memset(ntb, 0, offset);
        usb_ethernet__put16(ntb, (uint16_t)USB_ETHERNET__NTH16_SIGNATURE);
        usb_ethernet__put16(ntb + 2, (uint16_t)(USB_ETHERNET__NTH16_SIGNATURE >> 16));
        usb_ethernet__put16(ntb + 4, USB_ETHERNET__NTH16_SIZE);
        usb_ethernet__put16(ntb + 6, s_eth.tx_sequence++);
        usb_ethernet__put16(ntb + 8, (uint16_t)total);
        usb_ethernet__put16(ntb + 10, (uint16_t)ndp);
        usb_ethernet__put16(ntb + ndp, (uint16_t)USB_ETHERNET__NDP16_NO_CRC);
        usb_ethernet__put16(ntb + ndp + 2, (uint16_t)(USB_ETHERNET__NDP16_NO_CRC >> 16));
        usb_ethernet__put16(ntb + ndp + 4, USB_ETHERNET__NDP16_SIZE);
        usb_ethernet__put16(ntb + ndp + 8, (uint16_t)offset);
        usb_ethernet__put16(ntb + ndp + 10, (uint16_t)length);
        memcpy(ntb + offset, buffer, length);
        transfer->num_bytes = total;
    } else {
        memcpy(transfer->data_buffer, buffer, length);
        transfer->num_bytes = length;
    }
    if (usb_host_transfer_submit(transfer) == ESP_OK) return ESP_OK;
    portENTER_CRITICAL(&s_tx_lock);
    s_eth.tx_busy[slot] = false;
    portEXIT_CRITICAL(&s_tx_lock);
    return ESP_FAIL;
}

static void usb_ethernet__free_rx(void *handle, void *buffer) {
    (void)handle;
    free(buffer);
}

static esp_err_t usb_ethernet__attach(esp_netif_t *netif, void *args) {
    esp_netif_driver_base_t *driver = args;
    driver->netif = netif;
    const esp_netif_driver_ifconfig_t config = {
        .handle = driver, .transmit = usb_ethernet__transmit, .driver_free_rx_buffer = usb_ethernet__free_rx
    };
    return esp_netif_set_driver_config(netif, &config);
}

static esp_netif_t *usb_ethernet__netif_create(void) {
    static esp_netif_driver_base_t s_driver = {.post_attach = usb_ethernet__attach};
    if (s_netif != NULL) return s_netif;
    if (network__init() != BRUCE_OK) return NULL;
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_ETH();
    base.if_key = NETWORK__USB_ETHERNET_KEY;
    base.if_desc = "usb_eth";
    base.route_prio = USB_ETHERNET__ROUTE_PRIO;
    const esp_netif_config_t config = {.base = &base, .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH};
    esp_netif_t *netif = esp_netif_new(&config);
    if (netif == NULL) return NULL;
    if (esp_netif_attach(netif, &s_driver) != ESP_OK) {
        esp_netif_destroy(netif);
        return NULL;
    }
    s_netif = netif;
    (void)network__register(netif, BRUCE_NETIF_USB_ETHERNET, "usb0", NULL);
    return netif;
}

/* ---- Opening and closing ---- */

static usb_transfer_t *usb_ethernet__transfer(size_t size, uint8_t endpoint, usb_transfer_cb_t callback, int slot) {
    usb_transfer_t *transfer = NULL;
    if (usb_host_transfer_alloc(size, 0, &transfer) != ESP_OK) return NULL;
    transfer->num_bytes = size;
    transfer->device_handle = s_eth.device;
    transfer->bEndpointAddress = endpoint;
    transfer->callback = callback;
    transfer->context = (void *)(intptr_t)slot;
    /* A frame of a whole number of packets ends with an empty one. */
    if (!(endpoint & USB_B_ENDPOINT_ADDRESS_EP_DIR_MASK)) transfer->flags = USB_TRANSFER_FLAG_ZERO_PACK;
    return transfer;
}

static void usb_ethernet__flush(uint8_t endpoint) {
    (void)usb_host_endpoint_halt(s_eth.device, endpoint);
    (void)usb_host_endpoint_flush(s_eth.device, endpoint);
}

bool usb_ethernet__pause_notifications(void) {
    if (!s_eth.control_claimed) return false;
    uint8_t endpoint = s_eth.layout.notify_endpoint;
    usb_ethernet__flush(endpoint);
    while (s_eth.notify_busy) usb_host__step();
    if (usb_host_interface_release(s_eth.client, s_eth.device, s_eth.layout.control_interface) != ESP_OK) {
        (void)usb_host_endpoint_clear(s_eth.device, endpoint);
        return false;
    }
    s_eth.control_claimed = false;
    s_eth.link = -1; /* DHCP can still start while cable notifications are paused. */
    return true;
}

void usb_ethernet__resume_notifications(void) {
    if (s_eth.running && s_eth.notify != NULL && !s_eth.control_claimed) {
        unsigned refusals = hal_usb_host_refusals();
        s_eth.control_claimed =
            usb_host_interface_claim(s_eth.client, s_eth.device, s_eth.layout.control_interface, 0) == ESP_OK;
        usb_host__ignore_refusals(refusals); /* It works without. */
    }
}

/* Halt and flush cancel every submitted transfer. Pump their completion
 * callbacks before releasing the claimed interfaces. */
static void usb_ethernet__free_transfers(void) {
    if (s_eth.data_claimed) {
        usb_ethernet__flush(s_eth.layout.in_endpoint);
        usb_ethernet__flush(s_eth.layout.out_endpoint);
    }
    while (true) {
        bool busy = false;
        for (int i = 0; i < USB_ETHERNET__RX; ++i) busy |= s_eth.rx_busy[i];
        for (int i = 0; i < USB_ETHERNET__TX; ++i) busy |= s_eth.tx_busy[i];
        if (!busy) break;
        usb_host__step();
    }
    if (s_eth.notify != NULL) (void)usb_host_transfer_free(s_eth.notify);
    for (int i = 0; i < USB_ETHERNET__RX; ++i) {
        if (s_eth.rx[i] != NULL) (void)usb_host_transfer_free(s_eth.rx[i]);
    }
    for (int i = 0; i < USB_ETHERNET__TX; ++i) {
        if (s_eth.tx[i] != NULL) (void)usb_host_transfer_free(s_eth.tx[i]);
    }
}

void usb_ethernet__close(void) {
    if (s_eth.device == NULL) return;
    portENTER_CRITICAL(&s_tx_lock);
    s_eth.running = false;
    portEXIT_CRITICAL(&s_tx_lock);
    if (s_eth.netif != NULL) {
        network__bridge_usb_ready(false);
        /* Runs on lwIP's thread and waits for it: no transmit is under way after. */
        (void)esp_netif_action_stop(s_eth.netif, NULL, 0, NULL);
        s_eth.netif = NULL;
    }
    if (s_eth.address != 0) (void)status_icon__remove(USB_ETHERNET__STATUS_ICON_KEY);
    (void)usb_ethernet__pause_notifications();
    usb_ethernet__free_transfers();
    if (s_eth.data_claimed) (void)usb_host_interface_release(s_eth.client, s_eth.device, s_eth.layout.data_interface);
    memset(&s_eth, 0, sizeof(s_eth));
    ESP_LOGI(TAG, "adapter closed");
}

/* Reads how the device wants NTBs laid out and limits the ones it sends to
 * our receive transfers. */
static bool usb_ethernet__ncm_setup(usb_device_handle_t device, const usb_ethernet__layout_t *layout) {
    const uint8_t class_in =
        USB_BM_REQUEST_TYPE_DIR_IN | USB_BM_REQUEST_TYPE_TYPE_CLASS | USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    const uint8_t class_out =
        USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_CLASS | USB_BM_REQUEST_TYPE_RECIP_INTERFACE;
    uint8_t params[USB_ETHERNET__NCM_NTB_PARAMETERS_SIZE];
    uint16_t received = 0;
    if (!usb_host__control(device, class_in, USB_ETHERNET__GET_NTB_PARAMETERS, 0, layout->control_interface, params,
                           sizeof(params), &received) ||
        received < sizeof(params)) {
        ESP_LOGW(TAG, "NCM: no NTB parameters");
        return false;
    }
    uint32_t in_max = usb_ethernet__le32(params + 4);
    uint32_t out_max = usb_ethernet__le32(params + 16);
    uint16_t divisor = usb_ethernet__le16(params + 20);
    uint16_t remainder = usb_ethernet__le16(params + 22);
    uint16_t alignment = usb_ethernet__le16(params + 24);
    s_eth.ntb_out_max = out_max < USB_ETHERNET__NTB ? (uint16_t)out_max : USB_ETHERNET__NTB;
    s_eth.out_divisor = divisor >= 1 && divisor <= 64 ? divisor : 4;
    s_eth.out_remainder = remainder % s_eth.out_divisor;
    s_eth.ndp_out_alignment = alignment >= 4 && alignment <= 64 && (alignment & (alignment - 1)) == 0 ? alignment : 4;
    ESP_LOGI(TAG, "NCM: in %u, out %u, divisor %u+%u, alignment %u", (unsigned)in_max, (unsigned)out_max,
             s_eth.out_divisor, s_eth.out_remainder, s_eth.ndp_out_alignment);
    if (in_max > USB_ETHERNET__NTB) {
        /* dwNtbInMaxSize, and wNtbInMaxDatagrams (0: any) when the device takes it. */
        uint8_t size[8] = {0};
        size[0] = USB_ETHERNET__NTB & 0xFF;
        size[1] = USB_ETHERNET__NTB >> 8;
        uint16_t length = layout->ncm_capabilities & USB_ETHERNET__NCM_CAP_NTB_INPUT_8 ? 8 : 4;
        if (!usb_host__control(device, class_out, USB_ETHERNET__SET_NTB_INPUT_SIZE, 0, layout->control_interface, size,
                               length, NULL)) {
            ESP_LOGW(TAG, "NCM: NTB input size refused");
            return false;
        }
    }
    return true;
}

bool usb_ethernet__open(usb_host_client_handle_t client, usb_device_handle_t device,
                        const usb_device_desc_t *descriptor, const usb_config_desc_t *config) {
    if (s_eth.device != NULL || descriptor == NULL) return false;
    memset(&s_eth, 0, sizeof(s_eth));
    s_eth.client = client;
    s_eth.device = device;
    s_eth.link = -1;
    if (config == NULL || !usb_ethernet__parse(config, config->wTotalLength, &s_eth.layout)) {
        if (usb_ethernet__is_adapter(descriptor, config)) {
#if CONFIG_USB_HOST_ENABLE_ENUM_FILTER_CALLBACK
            usb_ethernet__learn(descriptor, config);
#else
            usb_ethernet__notify("Ethernet adapter", "No active CDC-ECM or NCM configuration");
#endif
        }
        s_eth.device = NULL;
        return false;
    }
    const usb_ethernet__layout_t *layout = &s_eth.layout;
    const char *failed = NULL;
    s_eth.data_claimed =
        usb_host_interface_claim(client, device, layout->data_interface, layout->data_alternate) == ESP_OK;
    if (!s_eth.data_claimed) failed = "claim";
    /* NCM's transfer blocks are agreed while the data interface is still
     * in its setting without endpoints. */
    if (failed == NULL && layout->ncm && !usb_ethernet__ncm_setup(device, layout)) failed = "NCM parameters";
    /* Claiming is the library's bookkeeping; the device hears of the
     * setting with the data endpoints only from SET_INTERFACE. */
    if (failed == NULL && layout->data_alternate != 0 &&
        !usb_host__control(device, USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_RECIP_INTERFACE,
                           USB_B_REQUEST_SET_INTERFACE, layout->data_alternate, layout->data_interface, NULL, 0, NULL)) {
        failed = "set interface";
    }
    bool own_mac = failed == NULL && usb_ethernet__read_mac(layout->mac_string, s_eth.mac);
    if (failed == NULL && !own_mac) {
        if (esp_read_mac(s_eth.mac, ESP_MAC_ETH) != ESP_OK) {
            failed = "MAC address";
        } else {
            ESP_LOGW(TAG, "Using fallback MAC");
        }
    }
    if (failed == NULL) {
        bool try_promiscuous = !own_mac || ethernet__bridge_available();
        uint16_t filter = USB_ETHERNET__FILTER | (try_promiscuous ? USB_ETHERNET__FILTER_PROMISCUOUS : 0);
        bool accepted = usb_host__control(device,
                                          USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_CLASS |
                                              USB_BM_REQUEST_TYPE_RECIP_INTERFACE,
                                          USB_ETHERNET__SET_PACKET_FILTER, filter, layout->control_interface,
                                          NULL, 0, NULL);
        s_eth.promiscuous = accepted && try_promiscuous;
        if (!accepted && !own_mac) {
            failed = "packet filter";
        } else if (!accepted && try_promiscuous) {
            (void)usb_host__control(device,
                                    USB_BM_REQUEST_TYPE_DIR_OUT | USB_BM_REQUEST_TYPE_TYPE_CLASS |
                                        USB_BM_REQUEST_TYPE_RECIP_INTERFACE,
                                    USB_ETHERNET__SET_PACKET_FILTER, USB_ETHERNET__FILTER,
                                    layout->control_interface, NULL, 0, NULL);
        }
    }
    if (failed == NULL && layout->notify_size >= 8) {
        /* A link notification can occupy a whole packet. Request one so
         * its callback does not have to wait for the next notification. */
        s_eth.notify = usb_ethernet__transfer(layout->notify_size, layout->notify_endpoint, usb_ethernet__notified, 0);
    }
    for (int i = 0; failed == NULL && i < USB_ETHERNET__RX; ++i) {
        size_t size = layout->ncm ? USB_ETHERNET__NTB : USB_ETHERNET__FRAME;
        s_eth.rx[i] = usb_ethernet__transfer(size, layout->in_endpoint, usb_ethernet__received, i);
        if (s_eth.rx[i] == NULL) failed = "memory";
    }
    for (int i = 0; failed == NULL && i < USB_ETHERNET__TX; ++i) {
        size_t size = layout->ncm ? USB_ETHERNET__NTB : USB_ETHERNET__FRAME;
        s_eth.tx[i] = usb_ethernet__transfer(size, layout->out_endpoint, usb_ethernet__sent, i);
        if (s_eth.tx[i] == NULL) failed = "memory";
    }
    if (failed == NULL) {
        esp_netif_t *netif = usb_ethernet__netif_create();
        if (netif == NULL || esp_netif_set_mac(netif, s_eth.mac) != ESP_OK) {
            failed = "network interface";
        } else {
            s_eth.netif = netif;
        }
    }
    if (failed != NULL) {
        if (!usb_host__out_of_channels()) usb_ethernet__notify("Ethernet setup failed", failed);
        usb_ethernet__close();
        return false;
    }
    portENTER_CRITICAL(&s_tx_lock);
    s_eth.running = true;
    portEXIT_CRITICAL(&s_tx_lock);
    esp_netif_action_start(s_eth.netif, NULL, 0, NULL);
    network__bridge_usb_ready(s_eth.promiscuous);
    s_eth.opened = xTaskGetTickCount();
    ESP_LOGI(TAG, "adapter %02x:%02x:%02x:%02x:%02x:%02x up", s_eth.mac[0], s_eth.mac[1], s_eth.mac[2], s_eth.mac[3],
             s_eth.mac[4], s_eth.mac[5]);
    usb_ethernet__resume_notifications();
    usb_ethernet__poll();
    return true;
}

/* Keeps the transfers going, and tells the interface (DHCP) and the user
 * of the cable and the address. */
void usb_ethernet__poll(void) {
    if (!s_eth.running) return;
    if (s_eth.control_claimed && !s_eth.notify_busy) {
        s_eth.notify_busy = usb_host_transfer_submit(s_eth.notify) == ESP_OK;
    }
    for (int i = 0; i < USB_ETHERNET__RX; ++i) {
        if (!s_eth.rx_busy[i]) s_eth.rx_busy[i] = usb_host_transfer_submit(s_eth.rx[i]) == ESP_OK;
    }
    int link = s_eth.link;
    if (link < 0 && xTaskGetTickCount() - s_eth.opened >= pdMS_TO_TICKS(USB_ETHERNET__LINK_GUESS_MS)) link = 1;
    if (link == 1 && !s_eth.link_up) {
        s_eth.link_up = true;
        ESP_LOGI(TAG, "cable connected");
        esp_netif_action_connected(s_eth.netif, NULL, 0, NULL);
    } else if (link == 0 && s_eth.link_up) {
        s_eth.link_up = false;
        ESP_LOGI(TAG, "cable unplugged");
        esp_netif_action_disconnected(s_eth.netif, NULL, 0, NULL);
        usb_ethernet__notify("Ethernet", "Cable unplugged");
    }
    esp_netif_ip_info_t info;
    uint32_t address = 0;
    if (s_eth.link_up && esp_netif_get_ip_info(s_eth.netif, &info) == ESP_OK) address = info.ip.addr;
    if (address == s_eth.address) return;

    s_eth.address = address;
    if (address == 0) {
        (void)status_icon__remove(USB_ETHERNET__STATUS_ICON_KEY);
        return;
    }
    (void)status_icon__push_named(USB_ETHERNET__STATUS_ICON_KEY, "lan-connect");
    char text[BRUCE_NOTIFICATION_TEXT_MAX];
    snprintf(text, sizeof(text), "Connected, " IPSTR, IP2STR(&info.ip));
    ESP_LOGI(TAG, "%s", text);
    usb_ethernet__notify("Ethernet", text);
    clock__notify_network_connected();
}

#else

/* Nothing without USB OTG; ISO C wants something in the file. */
typedef int usb_ethernet__none_t;

#endif
