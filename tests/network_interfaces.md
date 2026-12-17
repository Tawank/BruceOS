# Network interfaces (core_sdk/netif.h)

Needs a small ELF or JS test app calling `netif__*`, a USB Ethernet adapter in
Host mode and a laptop.

## Routing

1. With nothing connected, `netif__list()` shows no interface up and
   `netif__uplink()` is -1. Turn Wi-Fi on: `wlan0` and `ap0` appear.
2. Connect Wi-Fi, then plug in Ethernet with DHCP. The log says "internet now
   goes over usb0"; unplug it and it goes back to `wlan0`. Browser works
   throughout.
3. `netif__set_uplink(wlan0)` with both up: the route moves to Wi-Fi and stays
   there when Ethernet replugs. `netif__set_uplink(-1)` moves it back.
4. With mobile data on a cellular board, the same order holds: Ethernet, Wi-Fi,
   mobile data. Pages still resolve names after each switch (DNS follows).

## Wi-Fi to Ethernet

1. Wi-Fi connected. On `usb0`: `netif__set_ipv4({192.168.50.1/24, gateway 0})`,
   `netif__set_dhcp_server(true)`, `netif__set_nat(true)`.
2. The laptop on the adapter gets 192.168.50.x, gateway and DNS, and browses.
   `netif__leases()` lists it. The route stays on `wlan0`.
3. `netif__set_nat(false)`: the laptop loses the internet. `netif__set_ipv4(NULL)`
   stops the server and `usb0` takes DHCP again.

## Ethernet or mobile data to Wi-Fi

1. Ethernet up, access point started. `netif__set_dhcp_server(ap0, true)` and
   `netif__set_nat(ap0, true)`: a phone on the access point browses and gets
   the uplink's DNS server, not 192.168.4.1.

## Forwarding stays off

1. With NAT and forwarding off, a device on the access point that sets Bruce as
   its gateway reaches nothing beyond Bruce. `netif__set_forwarding(true)` lets
   it route (no NAT: the far network needs a route back).
2. An ELF app without the `network` permission is asked before any `netif__set_*`.
