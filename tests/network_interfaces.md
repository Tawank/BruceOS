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

## Concurrent Wi-Fi station and access point

1. Join a router with `wifi on`, then run `wifi ap start`. Verify
   `wifi status` shows both roles with their own SSIDs and IPv4 addresses.
2. Connect a phone to the Bruce hotspot. Verify the phone obtains a lease
   and can reach the hotspot address while Bruce can reach the router.
3. Enable Share internet for `ap0` and verify the phone can browse using the
   Wi-Fi station uplink. Use a hotspot subnet that differs from the router's.
4. Toggle the station off in the launcher and verify the phone stays on the
   hotspot. Toggle the station back on and verify both roles come up.
5. Stop the AP from the launcher and verify the station stays connected.
6. Start the AP first, then scan and connect to a router on a different channel.
   Verify the hotspot follows the router's channel and accepts or reconnects clients.
7. With both roles up, run `wifi off-all` and verify both interfaces stop.

## Ethernet or mobile data to Wi-Fi

1. Ethernet up, access point started. `netif__set_dhcp_server(ap0, true)` and
   `netif__set_nat(ap0, true)`: a phone on the access point browses and gets
   the uplink's DNS server, not 192.168.4.1.

## T-Display-P4 Ethernet bridge

1. Connect the onboard Ethernet port to a DHCP router and a supported USB
   Ethernet adapter to a client. Turn off Share internet on both ports.
2. Turn on Ethernet bridge under Network > Connections. Renew the client's
   DHCP lease and verify it gets an address and gateway from the router.
   Verify that hostname lookups and transfers work in both directions.
3. Unplug and reconnect an Ethernet cable. Verify forwarding resumes. Remove
   the USB adapter itself and verify bridge mode turns off and the onboard
   port resumes its previous IPv4 configuration.
4. With the adapter reattached, turn on Share internet on one Ethernet port.
   Verify that enabling the bridge reports that sharing must be turned off.

## Forwarding stays off

1. With NAT and forwarding off, a device on the access point that sets Bruce as
   its gateway reaches nothing beyond Bruce. `netif__set_forwarding(true)` lets
   it route (no NAT: the far network needs a route back).
2. An ELF app without the `network` permission is asked before any `netif__set_*`.

## Network menu (built-in `network` app)

1. Config > Launcher > Restore default menu, confirm: the main menu shows
   Network (WiFi, Ethernet, Cellular, Connections, Speed test, WebUI, TCP), and
   Config no longer has Mobile Data.
2. Network > Connections lists Wi-Fi, Access point, USB Ethernet, Mobile data with
   their addresses and "Internet over ..."; it updates by itself when a cable is
   plugged or Wi-Fi connects.
3. Network > Ethernet > Connection with USB not in Host mode offers "Switch USB
   to Host"; in Host mode without an adapter it says to plug one in.
4. On USB Ethernet: Share internet: ON. The laptop gets 192.168.5x.x and browses
   over Wi-Fi. OFF puts usb0 back on DHCP.
5. Prefer it for internet on Wi-Fi with Ethernet up: Connections says "Internet
   over: Wi-Fi"; Stop preferring goes back to Ethernet.
6. Set address > Fixed: 192.168.1.50/24, gateway, DNS; the screen shows "fixed
   address" and the values. Automatic (DHCP) undoes it.
7. Network > Cellular > Mobile data works as Config > Mobile Data did, plus
   Connection while the link is up. `config mobile` is gone; `network mobile
   data on|off`, `network mobile apn <name>` replace it.
8. Speed test names the link it ran over (Wi-Fi, Ethernet, Mobile data).
