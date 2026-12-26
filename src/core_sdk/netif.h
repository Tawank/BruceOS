#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core_sdk/result.h"

/**
 * @brief Bruce's network interfaces, and routing between them.
 *
 * Every link Bruce has registers here: the Wi-Fi station and access point,
 * USB Ethernet, mobile data, and later Ethernet modules. An app can list
 * them, pick which one carries Bruce's own traffic (the uplink), give one a
 * fixed address and a DHCP server, and share the uplink through it with NAT:
 * a router, a hotspot from Ethernet or mobile data, Wi-Fi to Ethernet.
 *
 * Addresses are IPv4 in host byte order, as net__parse_ipv4() gives them.
 * Changes stay until changed back or the interface goes away (Wi-Fi turned
 * off); they are not undone when the app that made them ends, so a tethering
 * app turns them off when it stops. Forwarding between interfaces is off
 * until netif__set_nat() or netif__set_forwarding() turns it on.
 */

/** Interfaces Bruce can have at once. */
#define BRUCE_NETIF_MAX 8
#define BRUCE_NETIF_NAME_MAX 8
/** DHCP leases netif__leases() remembers, newest kept. */
#define BRUCE_NETIF_LEASES_MAX 16

typedef enum {
    BRUCE_NETIF_WIFI_STATION,
    BRUCE_NETIF_WIFI_AP,
    BRUCE_NETIF_USB_ETHERNET,
    BRUCE_NETIF_ETHERNET, /**< An Ethernet chip or module, such as on SPI. */
    BRUCE_NETIF_CELLULAR,
    BRUCE_NETIF_OTHER,
} bruce_netif_kind_t;

typedef struct {
    int id; /**< For the other calls; stays while the interface exists. */
    bruce_netif_kind_t kind;
    char name[BRUCE_NETIF_NAME_MAX];    /**< "wlan0", "ap0", "usb0", "eth0", "ppp0". */
    uint8_t mac[6];                     /**< Zero for mobile data. */
    bool up;                            /**< Running, with an address. */
    bool uplink;                        /**< Carries Bruce's own traffic: the default route. */
    bool dhcp_client;                   /**< Its address comes from the network, else it is fixed. */
    bool dhcp_server;                   /**< Hands out addresses to devices on it. */
    bool nat;                           /**< Shares the uplink with the devices on it. */
    uint32_t ip, netmask, gateway, dns; /**< Zero when none. */
} netif__info_t;

#define BRUCE_NETIF_VLAN_ID_COUNT 4096

typedef struct {
    uint32_t untagged;
    uint32_t tagged[BRUCE_NETIF_VLAN_ID_COUNT]; /**< Indexed by outer VLAN ID. */
} netif__vlan_counters_t;

/**
 * Read onboard Ethernet receive counters accumulated since boot, modulo 2^32.
 * Counts complete 802.1Q and 802.1ad outer tags and frames without those tags.
 * A snapshot can span multiple frame arrivals. Returns unsupported if the
 * onboard Ethernet driver is unavailable.
 */
bruce_result_t netif__ethernet_vlan_counters(netif__vlan_counters_t *out);

/** Read the same counters for a registered Ethernet interface ID from netif__list(). */
bruce_result_t netif__vlan_counters(int id, netif__vlan_counters_t *out);

/** A fixed address. A zero gateway keeps the interface from becoming the uplink. */
typedef struct {
    uint32_t ip, netmask, gateway;
    uint32_t dns; /**< Zero for none. */
} netif__ipv4_t;

/** An address one of Bruce's DHCP servers handed out. */
typedef struct {
    int netif; /**< The interface it went out on. */
    uint32_t ip;
    uint8_t mac[6];
} netif__lease_t;

/**
 * @brief Lists the interfaces. Returns how many were copied, at most `capacity`.
 * Not permission-gated.
 *
 * @param out Receives the interfaces.
 * @param capacity Entries `out` holds; BRUCE_NETIF_MAX is always enough.
 */
int netif__list(netif__info_t *out, size_t capacity);

/**
 * @brief One interface. BRUCE_ERR_NOT_FOUND once it is gone. Not permission-gated.
 *
 * @param id From netif__list().
 * @param out Receives it.
 */
bruce_result_t netif__get(int id, netif__info_t *out);

/** Returns negotiated Ethernet link settings when available. Both outputs are required. */
bool netif__ethernet_link(int id, unsigned *speed_mbps, bool *full_duplex);

/** @brief The uplink's id, or -1 when Bruce is offline. Not permission-gated. */
int netif__uplink(void);

/** @brief The uplink netif__set_uplink() picked, or -1 when Bruce picks. Not permission-gated. */
int netif__uplink_choice(void);

/**
 * @brief Picks the uplink, or -1 to let Bruce pick: Ethernet, then Wi-Fi, then mobile data.
 *
 * While the one picked is down, Bruce picks as with -1, and returns to it
 * when it is back. An access point, or an interface with a DHCP server or no
 * gateway, is never the uplink.
 *
 * @param id From netif__list(), or -1.
 * @permission network
 */
bruce_result_t netif__set_uplink(int id);

/**
 * @brief Gives an interface a fixed address, or NULL to take one from DHCP again.
 *
 * Mobile data takes no fixed address (BRUCE_ERR_UNSUPPORTED), and an access
 * point always has one: NULL is refused there. Stops a DHCP server on it first
 * when going back to DHCP.
 *
 * @param id From netif__list().
 * @param config The address, or NULL.
 * @permission network
 */
bruce_result_t netif__set_ipv4(int id, const netif__ipv4_t *config);

/**
 * @brief Hands out addresses on an interface, from its own subnet.
 *
 * Devices get Bruce as their gateway and the uplink's DNS server. Needs a
 * fixed address first (BRUCE_ERR_INVALID_STATE) except on an access point,
 * which has one. Not on mobile data.
 *
 * @param id From netif__list().
 * @param enable true to start, false to stop.
 * @permission network
 */
bruce_result_t netif__set_dhcp_server(int id, bool enable);

/**
 * @brief Shares the uplink with the devices on an interface (NAT).
 *
 * One interface at a time: turning it on moves it from another. Turns on
 * forwarding while on. The interface needs an address.
 *
 * @param id The inside interface, from netif__list().
 * @param enable true to share, false to stop.
 * @permission network
 */
bruce_result_t netif__set_nat(int id, bool enable);

/** Whether the onboard and USB Ethernet interfaces are bridged. */
bool netif__bridge_enabled(void);

/**
 * @brief Connects onboard and USB Ethernet at layer 2, or restores their IPv4 settings.
 *
 * Both ports must be free of NAT and DHCP servers. While bridged they forward
 * Ethernet frames without hosting Bruce's IPv4 address or running DHCP.
 * The bridge stops if the USB adapter is removed.
 *
 * @permission network
 */
bruce_result_t netif__set_bridge(bool enable);

/**
 * @brief Routes packets between interfaces without NAT, for subnets that know Bruce as their router.
 *
 * Off by default, so that a device on one network can't reach another
 * through Bruce. netif__set_nat() forwards what it needs on its own.
 *
 * @param enable true to forward.
 * @permission network
 */
bruce_result_t netif__set_forwarding(bool enable);

/**
 * @brief Addresses Bruce's DHCP servers handed out, newest last.
 *
 * Returns how many were copied, at most `capacity`. A device that left keeps
 * its entry until it is pushed out or its interface goes away.
 *
 * @param out Receives them.
 * @param capacity Entries `out` holds; BRUCE_NETIF_LEASES_MAX is always enough.
 * @permission network
 */
int netif__leases(netif__lease_t *out, size_t capacity);

/** An IPv4 neighbor visible on the selected link. */
typedef struct {
    uint32_t ip;
    uint8_t mac[6];
} netif__neighbor_t;

/** Caller-owned discovery state. Initialize with netif__discover_start().
 * No resources are retained between polls, so stopping needs no cleanup. */
typedef struct {
    int id;
    uint32_t ip, netmask;
    uint32_t pending, next, last;
    int64_t ready_at_us;
} netif__discovery_t;

/**
 * @brief Prepares ARP discovery on an active Wi-Fi or Ethernet interface.
 * Searches usable addresses in the local subnet, limited to Bruce's own
 * /24 on larger subnets. Cellular and interfaces without IPv4 are excluded.
 * @permission network
 */
bruce_result_t netif__discover_start(int id, netif__discovery_t *scan);

/** Maximum number of neighbors returned by a single poll. */
#define BRUCE_NETIF_DISCOVERY_BATCH 8

/**
 * @brief Advances discovery without waiting for replies and returns a batch.
 * Call periodically until *complete is true. Returns the number of entries
 * written to out (which must hold BRUCE_NETIF_DISCOVERY_BATCH), or a negative
 * BRUCE_ERR_* on failure. ARP cache entries can outlive a disconnected peer.
 * @permission network
 */
int netif__discover_poll(netif__discovery_t *scan, netif__neighbor_t *out, bool *complete);


typedef enum {
    BRUCE_NETIF_DEVICE_UNKNOWN = 0,
    BRUCE_NETIF_DEVICE_PRINTER,
    BRUCE_NETIF_DEVICE_SCANNER,
    BRUCE_NETIF_DEVICE_MEDIA_PLAYER,
    BRUCE_NETIF_DEVICE_FILE_SERVER,
} netif__device_type_t;

/**
 * @brief Looks up recognizable DNS-SD services on the selected interface.
 * Blocks briefly. Writes one type per neighbor, initialized to UNKNOWN even
 * when lookup is unavailable. Types describe advertised services.
 * @permission network
 */
bruce_result_t netif__classify_neighbors(
    int id, const netif__neighbor_t *neighbors, size_t count, netif__device_type_t *types
);


#define BRUCE_NETIF_HOSTNAME_MAX 64

typedef struct {
    netif__device_type_t type;
    char hostname[BRUCE_NETIF_HOSTNAME_MAX]; /**< Empty when no hostname was available. */
} netif__neighbor_details_t;

/** Looks up advertised services and local DNS hostnames. Blocks briefly.
 * Provide one output entry per neighbor, up to 256. @permission network */
bruce_result_t netif__describe_neighbors(
    int id, const netif__neighbor_t *neighbors, size_t count, netif__neighbor_details_t *details
);


/**
 * Resolves names for up to BRUCE_NETIF_DISCOVERY_BATCH neighbors using
 * local leases and short reverse DNS queries. Does not query services.
 * @permission network
 */
bruce_result_t netif__lookup_neighbor_names(
    int id, const netif__neighbor_t *neighbors, size_t count, netif__neighbor_details_t *details
);

/** Returns a flash-backed vendor label for a known MAC prefix, or NULL. */
const char *netif__mac_vendor(const uint8_t mac[6]);

/**
 * Same lookup as netif__describe_neighbors(), with one optional service mask
 * per neighbor. Resolve set bits with netif__neighbor_service_name().
 * @permission network
 */
bruce_result_t netif__describe_neighbor_services(
    int id, const netif__neighbor_t *neighbors, size_t count, netif__neighbor_details_t *details, uint32_t *services
);

/** Returns the display name for a service mask bit index, or NULL. */
const char *netif__neighbor_service_name(unsigned index);

typedef struct {
    char name[64];
    char hostname[64];
    char txt[192]; /**< Requested text value, or empty when absent or too long. */
    uint32_t ip;  /**< IPv4 address in host order, or zero. */
    uint16_t port;
} netif__service_t;

/**
 * @brief Browse a DNS-SD TCP service on a Wi-Fi or Ethernet interface.
 * Returns a count or negative BRUCE_ERR_*. Capacity must be between 1 and 24.
 * txt_key is optional. This call can block for up to the query timeout.
 * @permission network
 */
int netif__browse_services(int id, const char *service, const char *txt_key,
                          netif__service_t *out, size_t capacity);
