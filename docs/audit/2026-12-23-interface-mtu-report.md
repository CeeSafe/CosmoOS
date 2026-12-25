# An interface's MTU: the report (2026-12-23)

Branch `interface-mtu`. Backlog NET-9's second half. An interface sent 1,500
bytes at a time whatever the network took. Clouds whose links carry a header
of their own name a smaller MTU in the DHCP lease (option 26), and the client
did not ask for it: each full-sized packet with DF was lost, and a connection
hung as soon as it carried more than a few hundred bytes, unless some router
said why.

## What changed

- **`netif_set_mtu`** changes it: 576 bytes at least, what the device
  registered with (`mtu_max`) at most. A NIC's buffers are for that length,
  so there are no jumbo frames.
- **By hand:** `SIOCSIFMTU`, so `ifconfig eth0 mtu 1400`. It took the
  current value only.
- **By the network:** the DHCP client asks for option 26 and applies it. An
  MTU longer than the device's counts as the device's, one below 576 as
  none. When a lease no longer names it, or ends, the device's own comes
  back. An MTU set by hand stands as long as the lease says what it said.
- **TCP:** a connection's MSS comes from its route's interface, both for one
  opened here and for one accepted; for IPv6 it was always 1,220. An open
  connection whose segments no longer fit cuts them anew, by the path a
  router's "fragmentation needed" already took.

## What it does not do

- The option is IPv4's. IPv6 routers name an MTU in their advertisements,
  which this does not read; IPv6 still sends at most 1,280 bytes over TCP.
- Raising the MTU does not lengthen an open connection's segments.
- The hardware address stays the device's (NET-9).

## Tests

- `test_tcp_link` "tcp-link-mtu" (host, ASan and UBSan): 10 MB over an
  interface of 1,400 bytes, and over one lowered to 1,400 and to 576 after
  3 MB. Each frame is held to the MTU of its moment, each byte is compared,
  and no transfer needs a timeout.
- `test_dhcp` "dhcp mtu" (host): a lease's MTU taken, kept, changed, longer
  than the device's, too short, gone with the lease, and beside one set by
  hand. The recorded digest is unchanged: the test folds the request without
  the one byte that asks for the option.
- `make test-net-login`, step g: `ifconfig` sets 1,280, a ping of 2,000
  bytes comes back, and 1,501 and 575 are refused.

- Whole boots with four CPUs under QEMU: x86-64 217.2 s, ARM64 259.2 s.
- `make host-test` passes, with the new parts of `test_dhcp` and `test_tcp_link`.
- `make test-net-login` passes, step g with it.
