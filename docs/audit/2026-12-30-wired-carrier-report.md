# A cable pulled out: the wired drivers tell of their link

2026-12-30, branch `wired-carrier`. Backlog NET-42, for eight of the eleven Ethernet drivers.

Before: a laptop with a cable and a Wi-Fi network joined had its route through the cable. With the cable pulled the
driver logged "link down" and told nobody: `eth0` stayed up with its lease and its routes, and what was sent went into
it. Neither SSH nor a VPN reached the laptop by its Wi-Fi, which was up and had an address, until
`ifconfig eth0 down` was typed.

After: `alx`, `igb`, `rtl8168`, `rtl8125`, `gve`, `ena`, `vmxnet3` and `usb_ether` register with `NETIF_NOCARRIER` when
probe finds no link, and their worker calls `netif_set_carrier` with what it read after every pass. The interface is
dormant while the cable is out, no route is through it, and another interface's is taken. When the cable is back, DHCP
starts anew.

`netif_set_carrier` is exported to modules. It returns at once when it is told what it knows; before, each call told
rtnetlink's watchers that something had changed.

**The C gate.** The export of `netif_set_carrier` is one more line of C: `wlan_floor.c`'s five exports moved into
`netif_floor.c`, and the file is gone (one line less in all).

## What an independent review found, and is fixed here

- `ena` and `gve` noted their link only after the flags were made, so they always registered without one, and DHCP
  began with the worker's first pass instead of at registration.
- A driver unregisters its interface before it joins its worker. A link that came at that moment could start a DHCP
  client after `netif_unregister` had stopped the old one, and nobody stopped the new one. `netif_set_carrier` looks
  again afterwards, under the lock that unregister marks the interface gone with.
- An address set by hand while a DHCP client was still asking was cleared when the link returned. Only the lease's own
  address is given up now.
- (The pull request's review.) A lease granted between the look at the client's address and its stop passed for an
  address set by hand, and stayed. The address is read under the hold of the lock that stops the client.

## Tests

- `test_netif`: a word told twice changes nothing and tells no watcher; an interface unregistered while its link comes.
- `test_dhcp`: an address set by hand stays through a restart of the client; a lease granted during it does not.
- The drivers' tests: what the stack was told at registration, with the link lost, with it back, and with no worker.
  `alx` has no such test, and QEMU has no such card.
- `tools/wired-carrier-probe.py`: passes; `--old`, without the worker's call, `test_igb`'s check of the lost link fails.

## In an emulator

The image booted under QEMU with KVM, two processors and two cards, `vmxnet3` and `igb`; the cables were pulled with the
monitor's `set_link`.

- Either card's cable out: its routes go, the default route is the other card's, and a ping through the other card is
  answered. The cable back: DHCP binds again, and pings through both cards are answered.
- `vmxnet3`'s cable out and back eight times: bound again each time, and no processor missed its ticks.
- The first runs warned of a processor without a timer tick for about 12 seconds ("hard lockup") after a link came back.
  That was the check's own doing: it did not read the serial console while it waited, and the kernel's log waits for the
  serial port with interrupts off. The unchanged kernel (`c24f2592`), with no cable touched, does the same when it
  logs to a console that nobody reads (three times of three), and does not when the console is read (none of three).

## On the laptop

2026-12-30, a release build of main with this change, a cable and a Wi-Fi network joined. The cable pulled: the default
route was Wi-Fi's within a second, and the laptop answered over its VPN again after 9 seconds, in which the VPN connected
anew. The cable back: the route was the cable's again, with the address it had, and no ping a second was lost.

## Open

- `e1000e`, `virtio_net` and `netvsc` say nothing yet (NET-42): they learn of the link where nothing may sleep, and have
  no worker.
- An address set with `IPV4_SET` at the very moment a link returns can be cleared by the client that starts over, or
  replaced by its lease. The window is the length of that restart.
- A link that comes after probe's wait (one to five seconds) no longer holds the boot for its address.
- ARM64 was built (debug), not booted.
