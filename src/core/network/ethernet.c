#include "ethernet.h"

#include "core_sdk/netif.h"
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32P4 && CONFIG_ETH_USE_ESP32_EMAC

#include "esp_eth.h"
#include "esp_eth_mac_esp.h"
#include "esp_eth_netif_glue.h"
#include "esp_eth_phy_ip101.h"
#include "esp_event.h"
#include "esp_log.h"
#include "ethernet_bridge.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/hal_gpio.h"
#include "network.h"

static const char *const TAG = "ethernet";
static esp_eth_handle_t s_driver;
static esp_netif_t *s_netif;
bruce_result_t netif__ethernet_vlan_counters(netif__vlan_counters_t *out) {
    if (out == NULL) return BRUCE_ERR_INVALID_ARGUMENT;
    if (s_driver == NULL) return BRUCE_ERR_UNSUPPORTED;
    return ethernet_bridge__vlan_counters(BRUCE_NETIF_ETHERNET, out);
}

bool ethernet__link_info(esp_netif_t *netif, unsigned *speed_mbps, bool *full_duplex) {
    if (s_driver == NULL || netif != s_netif || !esp_netif_is_netif_up(netif)) return false;

    eth_speed_t speed;
    eth_duplex_t duplex;
    if (esp_eth_ioctl(s_driver, ETH_CMD_G_SPEED, &speed) != ESP_OK ||
        esp_eth_ioctl(s_driver, ETH_CMD_G_DUPLEX_MODE, &duplex) != ESP_OK ||
        !esp_netif_is_netif_up(netif)) return false;
    if (speed != ETH_SPEED_10M && speed != ETH_SPEED_100M) return false;
    if (duplex != ETH_DUPLEX_HALF && duplex != ETH_DUPLEX_FULL) return false;

    *speed_mbps = speed == ETH_SPEED_100M ? 100 : 10;
    *full_duplex = duplex == ETH_DUPLEX_FULL;
    return true;
}

bool ethernet__bridge_available(void) { return s_driver != NULL; }

bool ethernet__set_promiscuous(bool enabled) {
    return s_driver != NULL && esp_eth_ioctl(s_driver, ETH_CMD_S_PROMISCUOUS, &enabled) == ESP_OK;
}

static esp_err_t ethernet__receive(esp_eth_handle_t driver, uint8_t *frame, uint32_t length, void *netif, void *info) {
    (void)driver;
    (void)info;
    return ethernet_bridge__receive(netif, BRUCE_NETIF_ETHERNET, frame, length);
}

static void ethernet__link_event(void *arg, esp_event_base_t base, int32_t event_id, void *data) {
    (void)base;
    if (*(esp_eth_handle_t *)data != arg) return;
    if (event_id == ETHERNET_EVENT_CONNECTED || event_id == ETHERNET_EVENT_DISCONNECTED ||
        event_id == ETHERNET_EVENT_STOP) {
        (void)network__update_route();
    }
}

void ethernet__start(void) {
    const hal_device_t *device = hal_device_find("ethernet_ip101");
    if (device == NULL) return;
    if (network__init() != BRUCE_OK) {
        ESP_LOGE(TAG, "Network initialization failed");
        return;
    }

    const hal_pin_t *reset = hal_device_pin(device, "reset");
    if (hal_pin_set(reset, false) != BRUCE_OK) {
        ESP_LOGE(TAG, "Could not release PHY reset");
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(50) + 1);

    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    eth_esp32_emac_config_t emac = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac.smi_gpio.mdc_num = hal_pin_soc_gpio(hal_device_pin(device, "mdc"));
    emac.smi_gpio.mdio_num = hal_pin_soc_gpio(hal_device_pin(device, "mdio"));
    emac.clock_config.rmii.clock_gpio = hal_pin_soc_gpio(hal_device_pin(device, "ref-clk"));
    emac.emac_dataif_gpio.rmii.tx_en_num = hal_pin_soc_gpio(hal_device_pin(device, "tx-en"));
    emac.emac_dataif_gpio.rmii.txd0_num = hal_pin_soc_gpio(hal_device_pin(device, "txd0"));
    emac.emac_dataif_gpio.rmii.txd1_num = hal_pin_soc_gpio(hal_device_pin(device, "txd1"));
    emac.emac_dataif_gpio.rmii.crs_dv_num = hal_pin_soc_gpio(hal_device_pin(device, "crs-dv"));
    emac.emac_dataif_gpio.rmii.rxd0_num = hal_pin_soc_gpio(hal_device_pin(device, "rxd0"));
    emac.emac_dataif_gpio.rmii.rxd1_num = hal_pin_soc_gpio(hal_device_pin(device, "rxd1"));

    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    phy_config.phy_addr = device->address;
    phy_config.reset_gpio_num = -1; /* Reset is on the board's GPIO expander. */

    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac, &mac_config);
    esp_eth_phy_t *phy = esp_eth_phy_new_ip101(&phy_config);
    esp_eth_handle_t driver = NULL;
    esp_eth_netif_glue_handle_t glue = NULL;
    esp_netif_t *netif = NULL;
    esp_event_handler_instance_t link_handler = NULL;
    esp_err_t error = ESP_ERR_NO_MEM;
    if (mac == NULL || phy == NULL) goto failed;

    esp_eth_config_t config = ETH_DEFAULT_CONFIG(mac, phy);
    error = esp_eth_driver_install(&config, &driver);
    if (error != ESP_OK) goto failed;

    esp_netif_config_t netif_config = ESP_NETIF_DEFAULT_ETH();
    netif = esp_netif_new(&netif_config);
    glue = esp_eth_new_netif_glue(driver);
    if (netif == NULL || glue == NULL) {
        error = ESP_ERR_NO_MEM;
        goto failed;
    }
    error = esp_netif_attach(netif, glue);
    if (error != ESP_OK) goto failed;
    error = esp_eth_update_input_path_info(driver, ethernet__receive, netif);
    if (error != ESP_OK) goto failed;

    if (network__register(netif, BRUCE_NETIF_ETHERNET, "eth0", NULL) < 0) {
        error = ESP_ERR_NO_MEM;
        goto failed;
    }
    /* Run after the glue has updated the netif's link state. */
    error = esp_event_handler_instance_register(ETH_EVENT, ESP_EVENT_ANY_ID, ethernet__link_event, driver,
                                                &link_handler);
    if (error != ESP_OK) goto failed;
    error = esp_eth_start(driver);
    if (error == ESP_OK) {
        s_netif = netif;
        s_driver = driver;
        return;
    }
    (void)esp_eth_stop(driver);

failed:
    ESP_LOGE(TAG, "IP101 initialization failed: %s", esp_err_to_name(error));
    if (link_handler != NULL) esp_event_handler_instance_unregister(ETH_EVENT, ESP_EVENT_ANY_ID, link_handler);
    if (netif != NULL) network__unregister(netif);
    if (glue != NULL) esp_eth_del_netif_glue(glue);
    if (driver != NULL) esp_eth_driver_uninstall(driver);
    if (netif != NULL) esp_netif_destroy(netif);
    if (phy != NULL) phy->del(phy);
    if (mac != NULL) mac->del(mac);
    (void)hal_pin_set(reset, true);
}

#else

bruce_result_t netif__ethernet_vlan_counters(netif__vlan_counters_t *out) {
    return out == NULL ? BRUCE_ERR_INVALID_ARGUMENT : BRUCE_ERR_UNSUPPORTED;
}

void ethernet__start(void) {}
bool ethernet__link_info(esp_netif_t *netif, unsigned *speed_mbps, bool *full_duplex) {
    (void)netif;
    (void)speed_mbps;
    (void)full_duplex;
    return false;
}
bool ethernet__bridge_available(void) { return false; }
bool ethernet__set_promiscuous(bool enabled) { (void)enabled; return false; }

#endif
