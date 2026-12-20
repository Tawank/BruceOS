#pragma once

#include "core_sdk/netif.h"

#define NETWORK_APP__REFRESH_MS 1000u

int network_app__cli(int argc, char **argv);
int network_app__list_gui(void);
int network_app__interface_gui(int id);
int network_app__missing_gui(const char *name);
int network_app__mobile_gui(void);
int network_app__mobile_cli(int argc, char **argv);
bruce_result_t network_app__vlan(bool gui, const char *name);

const char *network_app__kind_label(bruce_netif_kind_t kind);
bool network_app__wired(bruce_netif_kind_t kind);
const char *network_app__state(const netif__info_t *info);
int network_app__find(const char *name, netif__info_t *out);
const char *network_app__error(bruce_result_t result);
const char *network_app__bridge_error(bruce_result_t error);
bruce_result_t network_app__share(const netif__info_t *info, bool on, const char **why);

void network_app__format_address(const netif__info_t *info, char *out, size_t capacity);
void network_app__format_ip(uint32_t address, char *out, size_t capacity);
void network_app__format_mac(const uint8_t mac[6], char *out, size_t capacity);
bruce_result_t network_app__parse_fixed(const char *address, const char *gateway, const char *dns, netif__ipv4_t *out);
bruce_result_t network_app__address_gui(const netif__info_t *info);
