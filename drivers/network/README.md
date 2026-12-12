# drivers/network

NIC drivers producing and consuming mbufs. The network stack never depends on a specific NIC (Invariant 5).

That invariant had one implementation (virtio-net, `drivers/virtio/`) until `e1000e.c`, the Intel 82574L driver, which added nothing to the kernel's interface to work (`docs/drivers/e1000e/`). `QEMU_NIC=e1000e gmake test` runs the whole network suite over it; the default boot has both and `net-second-nic` makes the second take over from the first.

## alx: Qualcomm Atheros AR816x and Killer E2200/E2400/E2500

`alx.cee` is the module `alx`, written in CeeSafe (`drivers/ceesafe/README.md`). It is the built-in Ethernet of many
laptops (the MSI GE60's Killer E2200, `1969:e091`), and it binds the AR816x family's ids, `1969:` `e091`, `e0a1`,
`e0b1`, `1091`, `10a1` and the fast-Ethernet `1090` and `10a0`. QEMU models none of them, so a QEMU boot loads the
module and binds nothing.

The hardware's behaviour comes from FreeBSD's `alc(4)` and `atphy(4)`, cross-checked against OpenBSD's `alc`; the
code cites the BSD function each step follows. Bring-up is `alc_init_pcie` (ASPM left off), the PHY reset with its
vendor analog settings, the MAC reset, the station address reloaded from the EEPROM or flash, one MSI vector (with
PCI_COMMAND's interrupt-disable bit cleared again: these parts send no MSI while it is set), then `alc_init_locked`'s
programming and 1000/100/10 autonegotiation. It has one transmit ring (64 frames in flight, each copied into its own
DMA buffer) and one receive ring (fixed 2 KiB buffers, each frame copied into a fresh mbuf cluster); no offloads,
jumbo frames, Wake-on-LAN or power management. All its DMA memory is below 4 GiB. A worker thread reads the PHY
once a second (programming the MAC on a link change), takes what an interrupt left in the rings every 100 ms, and
restarts the device after a DMA error or a transmit hung for 5 s. Probe waits up to 5 s for a link, then registers
the first free `ethN` with DHCP (`NETIF_AUTOCONF`).

It logs at probe, for example:

    alx: 0000:03:00.0: Killer E2200, PCI rev 0x13, chip rev 0x..., FIFO .../... bytes, read request 512 bytes
    alx: 0000:03:00.0: eth0, MAC xx:xx:xx:xx:xx:xx, MSI vector N
    alx: eth0: link up, 1000 Mb/s, full duplex

It has not yet run on the hardware.
