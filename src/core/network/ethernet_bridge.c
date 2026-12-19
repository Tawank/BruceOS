#include "ethernet_bridge.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "esp_netif_net_stack.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/tcpip.h"

typedef struct {
    struct netif *first;
    struct netif *second;
} ethernet_bridge__ports_t;

static ethernet_bridge__ports_t s_ports; /* TCP/IP thread only. */
static atomic_bool s_enabled;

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

esp_err_t ethernet_bridge__receive(esp_netif_t *source, void *frame, size_t length) {
    if (frame == NULL) return ESP_ERR_INVALID_ARG;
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
