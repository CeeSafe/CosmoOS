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

## rtl8168: Realtek RTL8168/RTL8111, RTL8411 and Killer E2600

`rtl8168.cee` is the module `rtl8168`, written in CeeSafe on the pattern of `alx.cee`. It is the PCI Express gigabit
Ethernet of a great many boards and laptops, and it binds `10ec:8168`, `10ec:8161`, `10ec:2600` (Killer E2600) and
`10ff:8168` (TP-Link TG-3468 v2). The chip's revision comes from its TXCFG register: the 8168B, C, CP, D, DP, E, E-VL, F,
G, EP, GU, H and FP, the 8411 and the 8411B. Another revision is refused with its TXCFG value in the log and is not
written to. The 2.5-gigabit RTL8125 has its own driver, below; the PCI RTL8169 and the fast-Ethernet RTL810x are other chips and are
not driven.

The hardware's behaviour comes from FreeBSD's `re(4)` and `rgephy(4)`, cross-checked against OpenBSD's `re`; the code
cites the BSD function each step follows. Bring-up is D0 and ASPM off, a reset, the PHY woken, the station address from
the ID registers, one MSI vector, then `re_init_locked`'s programming and 1000/100/10 autonegotiation. It has one transmit
ring (128 descriptors, each with its own DMA buffer the frame is copied into and padded in) and one receive ring (256
descriptors with fixed buffers, each frame copied into a fresh mbuf cluster); no offloads, jumbo frames, Wake-on-LAN,
power management or PHY firmware patches. All its DMA memory is below 4 GiB. A worker thread reads the link and the rings
every 100 ms, repeats a transmit request the chip lost, negotiates again after 17 s without a link, and restarts the
device after a PCI error or a transmit hung for 5 s. Probe waits up to 5 s for a link, then registers the first free
`ethN` with DHCP (`NETIF_AUTOCONF`).

It logs at probe, for example:

    rtl8168: pci:03:00.0: RTL8168H/8111H (TXCFG 0x...) is eth0, MAC xx:xx:xx:xx:xx:xx, MSI vector N
    rtl8168: eth0: link up, 1000 Mb/s, full duplex

QEMU has no model of the chip, so a QEMU boot loads the module and binds nothing. `make host-test` runs the whole driver
against a simulated one (`tests/host/test_rtl8168.c`): every revision brought up, a frame each way and stopped its own
way; both rings around several times; bad and split frames; a full ring; lost transmit requests, a hung transmitter, a
PCI error, a device off the bus; the cable out and in; and every way probe can fail, with nothing left held.

It has not yet run on the hardware.

## rtl8125: Realtek RTL8125 and Killer E3000

`rtl8125.cee` is the module `rtl8125`, written in CeeSafe on the pattern of `rtl8168.cee`. It is the 2.5-gigabit port of
most PC boards made since 2020 that have a Realtek one (`10ec:8125`, and `10ec:3000`): the RTL8125A, B, BP and D, told
apart by their hardware revision. The interface comes from OpenBSD's `rge(4)`, and the code cites the function each step
follows; the settings of the chip's two PHYs are that driver's values, as tables, with its notice.

- 128 transmit and 256 receive descriptors, each with a fixed DMA buffer that a frame is copied to or from. The A and B
  have receive descriptors of 32 bytes, the others of 16.
- One MSI, unmoderated. The worker is `rtl8168`'s: it reads the link every 100 ms, takes what an interrupt left in the
  rings, and restarts the device after a PCI error or a transmit hung for 5 s. Here that sets the PHY up again too, so the
  link comes back a few seconds later.
- 10, 100, 1000 and 2500 Mb/s are offered.

Not in it: the patches that Realtek publishes for the chip's own two processors, which OpenBSD and Linux load from a
firmware package, so those run the programs in the chip's ROM; the RTL8126 and RTL8127 (5 and 10 Gb/s); checksum and
segmentation offload, several queues, VLAN tags in the descriptor, jumbo frames, Energy-Efficient Ethernet, wake-on-LAN,
and INTx (a machine without MSI). Backlog DRV-31.

It logs at probe, for example:

    rtl8125: pci:03:00.0: RTL8125B (TXCFG 0x...) is eth0, MAC xx:xx:xx:xx:xx:xx, MSI vector N
    rtl8125: eth0: link up, 2500 Mb/s, full duplex

QEMU has no model of the chip. `make host-test` runs the whole driver against a simulated one
(`tests/host/test_rtl8125.c`): every revision brought up, a frame each way and stopped, and `rtl8168`'s tests. What the
driver writes to set each revision up is pinned by its sum there, and was compared write by write with what `rge(4)`'s own
functions do to the same simulated registers (`docs/audit/2026-12-23-rtl8125-report.md`).

No real adapter has run it yet.

## vmxnet3: VMware's own adapter

`vmxnet3.cee` is the module `vmxnet3`, written in CeeSafe on the pattern of `rtl8168.cee`. It is the adapter a virtual
machine of ESXi, Workstation or Fusion has unless it was given another (`15ad:07b0`), on x86-64 and on AArch64. The
interface comes from the BSDs' drivers (FreeBSD's `vmxnet3`, OpenBSD's `vmx(4)`); the code cites the function each step
follows.

The device reads what it is to do from memory the driver shares with it, and takes commands in one register. A descriptor
is the device's when its generation bit equals the ring's, which flips each time round; the device answers in completion
rings that work the same way. The driver uses one queue each way and one MSI (the device masks it when it raises it):

- 128 transmit descriptors (127 used at once), each with its own DMA buffer the frame is copied into unpadded, and
  256 receive descriptors with fixed buffers, each frame copied into a fresh mbuf cluster. The device must have a second
  receive ring, which continues frames longer than one buffer: such a frame is dropped.
- Transport checksums both ways (`NETIF_CAP_TXCSUM`, `NETIF_CAP_RXCSUM`): the descriptor says where the sum starts and
  goes; a sum that starts past byte 1023, which it cannot say, is finished in software.
- A worker reads the link when the device says it changed and once a second, takes what an interrupt left in the rings
  every 100 ms, and restarts the device after a queue it stopped, a completion that names no descriptor it can, or a
  transmit hung for 5 s.

Not in it: several queues with receive-side scaling, segmentation and receive offloads, VLAN tags in the descriptor, jumbo
frames, wake-on-LAN, and INTx (a machine without MSI). Backlog DRV-28.

It logs at probe, for example:

    vmxnet3: pci:0b:00.0: revision 2 is eth0, MAC 00:0c:29:xx:xx:xx, MSI vector N
    vmxnet3: eth0: link up, 10000 Mb/s

`QEMU_NIC=vmxnet3 make test` runs the whole network suite over it on QEMU's model, which offers revision 1. `make
host-test` runs the whole driver against a simulated device (`tests/host/test_vmxnet3.c`), for what QEMU's does not do:
stopped queues, completions out of place, descriptors passed over, a hung transmitter, a device off the bus, the link out
and in, and every way probe can fail, with nothing left held.

VMware itself has not run it yet.

## igb: Intel's server and 2.5-gigabit adapters

`igb.cee` is the module `igb`, written in CeeSafe on the pattern of `vmxnet3.cee`. It drives the Intel adapters that came
after the ones `e1000e.c` knows, which most servers and small computers with Intel's network have: the 82576 and 82580,
the I350, the I210 and I211, and the I225 and I226 (with the I220 and I221) at 2.5 Gb/s. FreeBSD has two drivers for them,
`igb` and `igc`, whose registers and descriptors are the same in all this driver uses; what differs is the reset, where
the PHY is, and how 2500 Mb/s is offered. The interface comes from those two and OpenBSD's `igc(4)`; the code cites the
function each step follows.

- 128 frames in flight, each copied into its own DMA buffer, and each two descriptors: a context, which says where the
  transport header is, and the data. 256 receive descriptors with fixed buffers, each frame copied into a fresh mbuf
  cluster. A longer frame than one buffer is dropped.
- Transport checksums both ways (`NETIF_CAP_TXCSUM`, `NETIF_CAP_RXCSUM`): the device knows TCP's and UDP's places in a
  header; any other is finished in software.
- One MSI, at most 20,000 a second. A worker reads the link when the device says it changed and once a second, takes what
  an interrupt left in the rings every 100 ms, and restarts the device after another port's reset of the whole adapter or
  a transmit hung for 5 s.
- Frames for any address while the card is a bridge's port (`promisc`, `RCTL.UPE`), after a restart of the device too.
- The PHY is shared with the adapter's management firmware, so it is reached under their semaphore. A PHY the firmware
  keeps is left as the adapter's settings have it, with a line in the log: it negotiates by itself.

Not in it: ports wired to a fibre module, a backplane or an SGMII PHY (refused at probe), the 82575, the repair the BSDs
make to an I210 whose PLL does not start, several queues with receive-side scaling, segmentation offload, VLAN tags in the
descriptor, jumbo frames, flow control, Energy-Efficient Ethernet's settings, virtual functions, wake-on-LAN, and INTx (a
machine without MSI). Backlog DRV-29.

It logs at probe, for example:

    igb: pci:01:00.0: I210 is eth0, MAC a0:36:9f:xx:xx:xx, MSI vector N
    igb: eth0: link up, 1000 Mb/s, full duplex

`QEMU_NIC=igb make test` runs the whole network suite over QEMU's 82576. `make host-test` runs the whole driver against a
simulated device (`tests/host/test_igb.c`) that is each of the 27 adapters in turn, and for what QEMU's does not do: a PHY
the firmware keeps, frames over several buffers, a hung transmitter, another port's reset, a device off the bus, the link
out and in at every speed, and every way probe can fail, with nothing left held.

No real adapter has run it yet.

## ena: Amazon's Elastic Network Adapter

`ena.cee` is the module `ena`, written in CeeSafe on the pattern of `rtl8125.cee`. It is the only network adapter that an
EC2 machine of the Nitro kind has (`1d0f:ec20` and three relatives). The interface comes from FreeBSD's `ena(4)`, and the
code cites the function each step follows.

- The device is spoken to through queues in memory: commands and their answers, events, and two queues each way for frames.
  Its registers are read through memory too, unless its PCI revision says otherwise.
- 128 frames in flight and 255 receive buffers posted, each a fixed DMA buffer that a frame is copied to or from. Either
  way the device names the buffer it has finished with. One it does not have is not followed: the device is restarted.
- One MSI-X vector for frames. Commands are waited for, and the worker looks for events every 100 ms.
- The worker restarts the device when it asks, when it has given no sign of life for 6 s (it gives one each second) and when
  a transmit has hung for 5 s. A cloud machine has no console to repair its network from, so a restart that fails is tried
  again every 10 s.
- The device is told what runs here before it will make a queue. The interface has no number for CosmoOS, so the number is
  Linux's and the name is ours.

Not in it: transmit queues in the device's own memory ("LLQ"), which the newest machines are faster with; several queues
with receive-side scaling; checksum and segmentation offload; jumbo frames; interrupt moderation; the device's clock and its
statistics. Backlog DRV-32.

It logs at probe, for example:

    ena: pci:00:05.0 is eth0, MAC 0a:xx:xx:xx:xx:xx, MSI-X vector N
    ena: eth0: link up

QEMU has no model of the adapter. `make host-test` runs the whole driver against a simulated one (`tests/host/test_ena.c`),
which refuses what the interface forbids: frames finished out of order, buffers it does not have, a device that is silent,
hung, asks to be reset or refuses any command, at probe and at a restart, and every way probe can fail, with nothing left
held. FreeBSD's own code was run over the same simulated device: its commands and descriptors are the same
(`docs/audit/2026-12-24-ena-report.md`).

No machine at Amazon has run it yet.

## gve: Google's virtual network adapter (gVNIC)

`gve.cee` is the module `gve`, written in CeeSafe on the pattern of `ena.cee`. Google Cloud's newer machine types, and all
with an Arm processor, have no other network adapter (`1ae0:0042`); on older ones it can be chosen in place of the virtio
one. The interface comes from FreeBSD's `gve(4)`, and the code cites the function each step follows.

- The device offers queue formats, and the driver takes the first of three that it finds, as FreeBSD's does: `DQO` with raw
  bus addresses, `DQO` with page lists, `GQI` with page lists. `DQO` descriptors are little-endian and frames finish in any
  order, each by name; `GQI`'s are big-endian and finish in order, by a counter. A page list is told to the device before
  the queue that uses it.
- The queues have the sizes that the device says. Up to 128 frames are in flight, each in a fixed DMA buffer of its own.
  `DQO` has 256 receive buffers posted, `GQI` one for each entry, as it must: 4 MiB for the usual 1,024.
- One MSI-X vector each way. Commands are waited for, and the worker reads the device's status every 100 ms: the link, and
  whether it asks to be reset.
- The worker restarts the device when it asks, when a transmit has hung for 5 s, and when it names a frame or a buffer it
  does not have. A cloud machine has no console to repair its network from, so a restart that fails is tried again every
  10 s.
- The MTU is the device's, which is the cloud network's own (1,460 unless it was changed), and 1,500 at most. The device is
  told so when its own is larger.

Not in it: several queues with receive-side scaling, checksum and segmentation offload, jumbo frames, `GQI` with raw
addresses (FreeBSD has none either), and the device's statistics. Backlog DRV-33.

It logs at probe, for example:

    gve: pci:00:04.0 is eth0, MAC 42:01:xx:xx:xx:xx, queue format 3, MSI-X vector N
    gve: eth0: link up

QEMU has no model of the adapter. `make host-test` runs the whole driver against a simulated one (`tests/host/test_gve.c`),
every test with each of the formats: rings of the least and greatest sizes taken around, frames in parts, numbers the device
does not have, reports that come late, a frame that arrives as its interrupt is let back in, a restart refused or unanswered
at every step, every description it does not take, and every way probe can fail, with nothing left held. FreeBSD's own code
was run over the same simulated device (`docs/audit/2026-12-24-gve-report.md`).

No machine at Google has run it yet.

## iwm: Intel Wireless 3160 (Wi-Fi)

`iwm.cee` is the module `iwm`, the first driver of a Wi-Fi adapter: the Intel Dual Band Wireless-AC 3160 (`8086:08b3`,
`8086:08b4`), which is in the MSI GE60 2PC that CosmoOS was tried on. It is the half of Wi-Fi that knows a chip; the half
that knows 802.11 is the kernel's (`kernel-services/network/wlan.cee`, docs/kernel-services/network/design.md, "Wi-Fi").
The hardware's behaviour comes from OpenBSD's `iwm(4)`, cross-checked against FreeBSD's, and the code cites the function
each step follows. It scans, joins a network and carries its frames at 802.11a/b/g's rates (backlog DRV-48).

**The firmware file.** The chip does nothing until its driver has handed it a program of Intel's. The driver reads it
from `/lib/firmware/iwm-3160-17`, which is Intel's `iwlwifi-3160-17.ucode` under the name OpenBSD gives it; Intel
publishes it under its own licence, and CosmoOS's images do not carry it. Without the file the adapter is found and
listed, and a scan fails with a line in the log that names the file.

- The chip is started when it is first asked to scan, not when it is found: the file is on the disk, and the disk's
  root is not there when modules load. Probe maps the chip, gets its memory and its interrupt and registers the adapter
  without an address; the first scan loads the firmware, reads the address from the chip's own memory and tells the
  Wi-Fi layer, which makes `wlan0` then.
- A start is OpenBSD's `iwm_init`: the "init" program once for the address and the channels the chip may use, again
  for the radio's calibration, whose results are kept and handed to the "regular" program, which is then configured.
- One firmware: the 3160's version 17, as the file describes itself. A file that expects of its driver what this one
  does not do (another numbering of the queues, the newer scan interface, a second processor's program, paging) is
  refused with a line that says what.
- A scan is the chip's own, of every channel its memory allows, 2.4 GHz and 5 GHz. It listens only, unless a network is
  asked for by name; then it asks on the channels where asking is allowed. Every management frame it hears goes to the
  Wi-Fi layer with its channel and strength.
- A join is OpenBSD's `iwm_auth`: the radio's first context moved to the network's channel, this station's context
  added, the two bound, the access point added as the station frames go to, and two beacons' time asked for, in which
  the Wi-Fi layer authenticates and associates. From then on frames are taken.
- Once the access point took the station (`assoc`), the driver waits for one of its beacons, because the firmware
  wants to know when the access point's DTIM is, and then tells it what `iwm_run` tells: the association, how the
  station listens, that all of the radio's time is this network's, and the rates.
- A frame out is copied into a place of its own in the firmware's first data queue, with the command that says how
  to send it. The station's own frames go at the network's lowest basic rate. Data goes by a table of sixteen rates
  that begins where the strength of the access point's beacon suggests and ends at the lowest basic rate; the
  firmware takes the next with every retry. There is no rate control beyond that in this version. A report from the
  firmware frees a frame's place; no more than 224 wait at a time, and the stack is told `-ENOBUFS` beyond that.
- The firmware is given no key. Frames come up as they came and go out as they are handed down; WPA2's CCMP is the
  layer's (`wpa.cee`).
- Leaving takes back what a join and an association told, in the reverse order, after what was still on its way went
  out or was flushed. A scan while joined leaves the network for 120 time units at most at a time.
- One MSI. Commands are sent one at a time and each is waited for. An error of the firmware or the hardware, or the
  radio's switch, stops the chip and ends a running scan with an error; the next scan or join starts the chip again.
  So does a firmware that does not follow a leave. Which answers count is `iwm(4)`'s choice here too: the binding's,
  the station's and every command that goes unanswered fail a join; a mark of failure on an answer `iwm(4)` does not
  read is a line in the log.

Not in it yet: rate control that follows what gets through, 802.11n's and 802.11ac's rates and aggregation, power
saving, the firmware's own encryption, the firmware's word that beacons are missing (the layer notices their silence
itself), Bluetooth coexistence beyond telling the firmware that there is none to arrange, and the 7260, 3165, 7265
and 8260 families that `iwm(4)` also drives. Backlog DRV-48.

It logs at probe and at the first scan, for example:

    iwm: pci:03:00.0: Intel Wireless 3160, hw rev 0x160, MSI vector N, wlan0; its firmware /lib/firmware/iwm-3160-17 is loaded at the first scan
    iwm: pci:03:00.0: hw rev 0x160, firmware 17, address 3c:a9:f4:xx:xx:xx, N channels

QEMU has no model of the adapter. `make host-test` runs the whole driver against a simulated chip
(`tests/host/test_iwm.c`) that runs "firmware" from a file the test makes: it takes the pieces only as the file has
them, answers each command only when it is the one the real firmware's interface describes, and counts as misuse a
register touched while the chip may sleep, DMA outside the driver's memory, and a command sent before the scheduler is
set up. The tests: found and removed without a start; the first scan, frame by frame; the receive ring taken around;
each layout of the firmware's first word; no file, and each file that is refused; every step of a start failing, and
the next scan working; the firmware, the hardware and the radio's switch failing while it runs; every way probe can
fail, with nothing left held; removal during a scan, and a chip whose DMA does not stop; going on where OpenBSD's
driver goes on; a network joined, used and left, each command and each frame held against what the firmware's
interface describes; the joins that are refused, and the high band; the queue of frames, full, around the ring, with
reports that come late or never; and the firmware refusing each step of a join, an association and a leave. With
`COSMO_IWM_FIRMWARE=<path>` the same tests run with Intel's own file in place of the made one, which checks that the
driver reads it as it is (`docs/audit/2026-12-29-wifi-iwm-report.md`).

No real adapter has run it yet.
