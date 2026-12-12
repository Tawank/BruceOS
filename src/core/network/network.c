#include "network.h"

#include <stdatomic.h>
#include <stdbool.h>

#include "esp_event.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static StaticSemaphore_t s_network_mutex_storage;
static SemaphoreHandle_t s_network_mutex;
static portMUX_TYPE s_network_init_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_network_initialized;
static _Atomic(esp_netif_t *) s_usb_ethernet;

bruce_result_t network__init(void) {
    if (s_network_mutex == NULL) {
        portENTER_CRITICAL(&s_network_init_mux);
        if (s_network_mutex == NULL) {
            s_network_mutex = xSemaphoreCreateMutexStatic(&s_network_mutex_storage);
        }
        portEXIT_CRITICAL(&s_network_init_mux);
    }

    xSemaphoreTake(s_network_mutex, portMAX_DELAY);
    if (s_network_initialized) {
        xSemaphoreGive(s_network_mutex);
        return BRUCE_OK;
    }

    esp_err_t err = esp_netif_init();
    /* The default loop carries netif, DHCP and HTTP client events; it stays,
     * since Wi-Fi and mobile data come and go independently. */
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        xSemaphoreGive(s_network_mutex);
        return BRUCE_ERR_IO;
    }
    s_network_initialized = true;
    xSemaphoreGive(s_network_mutex);
    return BRUCE_OK;
}

void network__register_usb_ethernet(esp_netif_t *netif) {
    atomic_store(&s_usb_ethernet, netif);
}

esp_netif_t *network__usb_ethernet_online(void) {
    esp_netif_t *ethernet = atomic_load(&s_usb_ethernet);
    esp_netif_ip_info_t info;
    if (ethernet != NULL && esp_netif_is_netif_up(ethernet) &&
        esp_netif_get_ip_info(ethernet, &info) == ESP_OK && info.ip.addr != 0) {
        return ethernet;
    }
    return NULL;
}
