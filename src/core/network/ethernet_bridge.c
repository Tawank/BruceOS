#include "ethernet_bridge.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_netif_net_stack.h"
#include "freertos/FreeRTOS.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/tcpip.h"
#include "sdkconfig.h"

typedef struct {
    struct netif *first;
    struct netif *second;
} ethernet_bridge__ports_t;

static ethernet_bridge__ports_t s_ports; /* TCP/IP thread only. */
static atomic_bool s_enabled;

typedef _Atomic uint32_t ethernet_bridge__vlan_count_t;

static portMUX_TYPE s_vlan_lock = portMUX_INITIALIZER_UNLOCKED;

typedef struct {
    ethernet_bridge__vlan_count_t untagged;
    _Atomic(ethernet_bridge__vlan_count_t *) tagged;
} ethernet_bridge__vlan_counts_t;

static ethernet_bridge__vlan_counts_t *ethernet_bridge__vlan_port(bruce_netif_kind_t kind) {
#if CONFIG_IDF_TARGET_ESP32P4 && CONFIG_ETH_USE_ESP32_EMAC
    static ethernet_bridge__vlan_counts_t onboard;
    if (kind == BRUCE_NETIF_ETHERNET) return &onboard;
#endif
#if CONFIG_SOC_USB_OTG_SUPPORTED
    static ethernet_bridge__vlan_counts_t usb;
    if (kind == BRUCE_NETIF_USB_ETHERNET) return &usb;
#endif
    (void)kind;
    return NULL;
}

/* Keep the table for the port kind once allocated, as with the untagged count. */
static ethernet_bridge__vlan_count_t *ethernet_bridge__tagged(ethernet_bridge__vlan_counts_t *port) {
    ethernet_bridge__vlan_count_t *counts = atomic_load_explicit(&port->tagged, memory_order_acquire);
    if (counts) return counts;

    counts = heap_caps_calloc(BRUCE_NETIF_VLAN_ID_COUNT, sizeof(*counts), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!counts) counts = heap_caps_calloc(BRUCE_NETIF_VLAN_ID_COUNT, sizeof(*counts), MALLOC_CAP_8BIT);
    if (!counts) return NULL;
    for (size_t vid = 0; vid < BRUCE_NETIF_VLAN_ID_COUNT; ++vid) atomic_init(&counts[vid], 0);

    ethernet_bridge__vlan_count_t *existing = NULL;
    if (atomic_compare_exchange_strong_explicit(&port->tagged, &existing, counts,
                                                memory_order_acq_rel, memory_order_acquire)) return counts;
    heap_caps_free(counts);
    return existing;
}

static void ethernet_bridge__count_vlan(bruce_netif_kind_t kind, const uint8_t *frame, size_t length) {
    if (length < 14) return;
    ethernet_bridge__vlan_counts_t *port = ethernet_bridge__vlan_port(kind);
    if (port == NULL) return;

    uint16_t ethertype = ((uint16_t)frame[12] << 8) | frame[13];
    if (ethertype == 0x8100 || ethertype == 0x88a8) {
        if (length < 18) return;
        uint16_t vid = ((uint16_t)(frame[14] & 0x0f) << 8) | frame[15];
        ethernet_bridge__vlan_count_t *counts = ethernet_bridge__tagged(port);
        if (counts) {
            /* The table can be in PSRAM, where atomic read-modify-write is target dependent. */
            portENTER_CRITICAL(&s_vlan_lock);
            uint32_t previous = atomic_load_explicit(&counts[vid], memory_order_relaxed);
            atomic_store_explicit(&counts[vid], previous + 1, memory_order_relaxed);
            portEXIT_CRITICAL(&s_vlan_lock);
        }
    } else {
        atomic_fetch_add_explicit(&port->untagged, 1, memory_order_relaxed);
    }
}

bruce_result_t ethernet_bridge__vlan_counters(bruce_netif_kind_t kind, netif__vlan_counters_t *out) {
    const ethernet_bridge__vlan_counts_t *port = ethernet_bridge__vlan_port(kind);
    if (port == NULL) return BRUCE_ERR_UNSUPPORTED;
    out->untagged = atomic_load_explicit(&port->untagged, memory_order_relaxed);
    const ethernet_bridge__vlan_count_t *counts = atomic_load_explicit(&port->tagged, memory_order_acquire);
    if (!counts) {
        memset(out->tagged, 0, sizeof(out->tagged));
        return BRUCE_OK;
    }
    for (size_t vid = 0; vid < BRUCE_NETIF_VLAN_ID_COUNT; ++vid)
        out->tagged[vid] = atomic_load_explicit(&counts[vid], memory_order_relaxed);
    return BRUCE_OK;
}

static esp_err_t ethernet_bridge__clear_default_on_tcpip(void *context) {
    (void)context;
    if (netif_default != NULL && (netif_default == s_ports.first || netif_default == s_ports.second))
        netif_set_default(NULL);
    return ESP_OK;
}

void ethernet_bridge__clear_default(void) {
    (void)esp_netif_tcpip_exec(ethernet_bridge__clear_default_on_tcpip, NULL);
}

static esp_err_t ethernet_bridge__set_on_tcpip(void *context) {
    s_ports = *(ethernet_bridge__ports_t *)context;
    atomic_store(&s_enabled, s_ports.first != NULL && s_ports.second != NULL);
    return ESP_OK;
}

esp_err_t ethernet_bridge__set(esp_netif_t *first, esp_netif_t *second) {
    ethernet_bridge__ports_t ports = {
        .first = first != NULL ? esp_netif_get_netif_impl(first) : NULL,
        .second = second != NULL ? esp_netif_get_netif_impl(second) : NULL,
    };
    if (first != NULL && (ports.first == NULL || ports.second == NULL)) return ESP_ERR_INVALID_STATE;
    return esp_netif_tcpip_exec(ethernet_bridge__set_on_tcpip, &ports);
}

static err_t ethernet_bridge__forward(struct pbuf *packet, struct netif *source) {
    struct netif *target = NULL;
    if (source == s_ports.first) target = s_ports.second;
    if (source == s_ports.second) target = s_ports.first;
    if (target != NULL && netif_is_up(target) && netif_is_link_up(target)) {
        (void)target->linkoutput(target, packet);
    }
    pbuf_free(packet);
    return ERR_OK;
}

esp_err_t ethernet_bridge__receive(esp_netif_t *source, bruce_netif_kind_t kind, void *frame, size_t length) {
    if (frame == NULL) return ESP_ERR_INVALID_ARG;
    ethernet_bridge__count_vlan(kind, frame, length);
    if (!atomic_load(&s_enabled)) return esp_netif_receive(source, frame, length, NULL);

    /* IEEE bridge-local control traffic stays on its own link. */
    static const uint8_t reserved[] = {0x01, 0x80, 0xc2, 0x00, 0x00};
    const uint8_t *bytes = frame;
    if (length < 14 || length > UINT16_MAX ||
        (memcmp(bytes, reserved, sizeof(reserved)) == 0 && bytes[5] <= 0x0f)) {
        free(frame);
        return ESP_OK;
    }

    struct pbuf *packet = pbuf_alloc(PBUF_RAW, (u16_t)length, PBUF_RAM);
    if (packet != NULL) memcpy(packet->payload, frame, length);
    free(frame);
    if (packet == NULL) return ESP_ERR_NO_MEM;
    if (tcpip_inpkt(packet, esp_netif_get_netif_impl(source), ethernet_bridge__forward) == ERR_OK) return ESP_OK;
    pbuf_free(packet);
    return ESP_FAIL;
}
