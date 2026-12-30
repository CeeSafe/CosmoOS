# Wi-Fi: the interface is set up when it is made

2026-12-30, branch `wifi-up`. Backlog DRV-48, after the first joins on the owner's laptop (an MSI GE60 2PC with an
Intel 3160).

Before: `wlan.cee` registered `wlan0` with no link and left it down, and nothing else set it up: not the driver, not
`wifi join`, not `wifi up` at a start. A network joined had a link and no address. `ifconfig wlan0 up` after the join
set the interface up and kicked its DHCP client, and there was none to kick: the client of an interface that is
registered without a link starts when the link comes, and the link had come while the interface was down. Only a join
after the `ifconfig` asked for an address. The laptop's log on 2026-12-30 has three joins, at 09:18:54, 09:22:16 and
09:22:36, no warning between them (every lost link logs one, so each was asked for), and DHCP after the third.

After: the interface is set up when it is made (`netif_set_up(nif, true)` after `netif_register`, as every Ethernet
driver does). Without a link that is dormant (`NETIF_DORMANT`): nothing is sent, nothing routes through it, and boot
does not wait for it, as before. The first join's link makes it up and its address is asked for
(`netif_set_carrier`). `ifconfig wlan0 down` still takes it down, and it stays down until it is set up again.

The other half, an interface that is down when its link comes and is set up later, is the groundwork's
(`wifi-groundwork-review`: the address is asked for when the link comes, and `netif_set_up` kicks the client).

## Tests

`test_wlan`, "an adapter comes and goes": its stand-in for the stack counts `netif_set_up`, which must be for the
interface just registered and must say up. One call for an adapter that registers with its address; none for one
without an address, nor for an interface the stack refuses or that has no memory; one when the address comes
(`wlan_address`). `test_wlansta`, which links `wlan.cee` too, has the stand-in.

`tools/wlan-up-probe.py`: fixed, `test_wlan` passes; `--old`, without the call, the check `g_set_up == 1` fails.
That the link then starts DHCP on a dormant interface is `test_netif`'s "a link that comes and goes", from the
groundwork.

## Also corrected

`docs/userland/design.md` said that the DHCP client configures the interface once it has a link, which was not so.
`docs/guide/limitations.md` said "No Wi-Fi".

## What the laptop's checks also showed, and is not this unit's

- `/dev/net/wlan`'s `dropped` (6 there) is the station's own count: frames it sets aside before they are packets,
  such as its own broadcasts sent back by the access point, a repeated frame, or one for a key it does not have.
  `ifconfig`'s count is the stack's (a full queue), and was 0. Both are right.
- With the cable in and both interfaces on one network, `ping -I` with the Wi-Fi's address leaves by the cable: the
  route that comes first decides, not the source address. And `ping -I wlan0` cannot bind to an interface: there is
  no `SO_BINDTODEVICE`. Neither is the driver's; with the cable in, nothing chooses the Wi-Fi.

## What could not be tested

The laptop is on the owner's network and was read through the owner's own computer, not from where this was written.
It ran a build from before the review's fixes. Its first run is written up in a comment on pull request 800: a scan
in 4.8 s with 12 entries on both bands; a WPA2 join on channel 36, `wifi leave`, and `wifi up` with the kept
passphrase; and, with the interface set up by hand and the wired one down for 50 seconds, DHCP, 20 of 20 pings to the
router, a 10 MB download and a VPN tunnel that stayed up, with no firmware error in the log. The same run found this
fault. A run of the build with this change and the review's fixes is still to do, and so are an open network, a weak
signal, a long run and throughput.
