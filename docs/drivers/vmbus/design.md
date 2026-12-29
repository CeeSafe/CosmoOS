# VMBus, storvsc and netvsc: design

A Hyper-V generation-2 machine has no PCI devices: its disks and network
adapters are synthetic devices on VMBus, a channel protocol over the
hypervisor's synthetic interrupt controller (SynIC). Backlog DRV-20 and
DRV-22. `drivers/vmbus/vmbus.cee` is the guest's side, in CeeSafe, in the
kernel image (like the PCI core), and drives the SCSI controllers (storvsc);
`drivers/vmbus/netvsc.cee` drives the network adapters (netvsc) over the
channel functions `vmbus.cee` exports. `kernel/arch/x86_64/hvcall.S` holds
the hypercall page and the CPUID and MSR instructions they need.

## Where it runs

`bootfs_disks_ready` (`kernel/core/bootfs.cee`) calls `vmbus_init` first,
after the boot modules have loaded and before the partition scan and
`root=`. It returns at once unless CPUID says Microsoft's hypervisor
(leaf 0x40000000 "Microsoft Hv", 0x40000001 "Hv#1") with the SynIC, the
hypercall MSRs and VP indexes (0x40000003 EAX bits 2, 5 and 6). On
AArch64, `kernel/arch/aarch64/hvcall.S` has stubs whose CPUID answers
zeros, so the same call finds nothing.

`vmbus_init` pins its thread to the CPU it is on for the whole set-up:
the SynIC is per CPU, and that CPU's is the one used.

## The steps

| Step | What happens |
|---|---|
| Hypercalls | the guest OS id (open source, OS type 0x43) to `HV_X64_MSR_GUEST_OS_ID`, then the hypercall page's physical address (`vm_query` of a page-aligned block of `hvcall.S`'s text, int3 until then) and its enable bit to `HV_X64_MSR_HYPERCALL`; refused if the bit does not stay set |
| SynIC | a message page (SIMP), an event-flags page (SIEFP), SINT2 on a vector from `irq_request_msi` on this CPU (unmasked, no auto-EOI: the local APIC's EOI ends it), then SCONTROL's enable |
| Connection | INITIATE_CONTACT for protocol 5.3, 5.2, 5.1 and 5.0 in turn (SINT2 named, two zeroed monitor pages), on message connection 4 and then the one VERSION_RESPONSE gives; REQUESTOFFERS; offers kept (32 at most) until ALLOFFERS_DELIVERED |
| A channel | one DMA allocation, half for the guest's ring and half for the host's (storvsc: 8 pages each; netvsc: 32), given as a GPADL (handles from 0xE1E10), then OPENCHANNEL to this CPU's VP with the page the host's ring starts at |
| A GPADL | the first 26 page numbers in a GPADL_HEADER, the rest 28 at a time in GPADL_BODY messages, one GPADL_CREATED for all |
| storvsc | per SCSI controller offer (class `ba6163d9-04a1-4d29-b605-72e2ffb1dc7f`): BEGIN_INITIALIZATION, QUERY_PROTOCOL_VERSION (6.2, 6.0, 5.1: each has the 52-byte SCSI request), QUERY_PROPERTIES, END_INITIALIZATION; then LUNs 0-63 of target 0 by INQUIRY and READ CAPACITY (10, then 16 when needed; four tries for unit attention) |
| netvsc | per network adapter offer (class `f8615163-df3e-46c5-913f-f2d2f965ed0e`): below |
| Disks | a disk (type 0) or CD-ROM (type 5) with a block of 512-4096 bytes becomes a blkdev `sd<letter>`, CD-ROMs read-only |

Messages are read by polling SINT2's slot of the message page from
`vmbus_init` (clear the type, then the end-of-message MSR if the host
has more queued). After `vmbus_init` returns, nothing reads that slot:
a later offer or rescind waits unread, so hot-plug is not handled.

## Rings

Each direction is a header page (write index, read index, interrupt
mask, pending-send size) and a circle of packets: a 16-byte descriptor
(type, data offset and length in 8-byte units, flags, transaction id),
the data, padding to 8 bytes, and 8 bytes giving where the packet
started. The guest writes its ring under the controller's spin lock
(interrupts off), stores the write index with sequential consistency
and signals the host (HvSignalEvent, fast, on the offer's connection
id) only if the host had read everything before the packet and does not
mask signals (the header's interrupt mask): a host that is still reading
finds the packet by itself. Hyper-V stops reading the ring of a guest
that sends many signals it does not need for about five seconds. The
guest reads the host's ring from the interrupt only, and signals when
the host has said it waits for room.

## Requests

32 slots per controller, each with a 64 KiB bounce buffer, physically
contiguous, so one GPA-direct range of page numbers describes it. A
blkdev's `max_sectors` is 64 KiB of blocks; it takes single-buffer bios
(`max_segments` 0). `submit` takes a free slot under the lock, copies a
write's data in, and sends READ or WRITE (10), or (16) beyond 32-bit
LBAs or 65535 blocks, or SYNCHRONIZE CACHE (10) for a flush; with no
free slot, or no room in the ring, it returns `-EAGAIN` and the block
layer submits again when a completion comes. PREFLUSH and FUA are the
block layer's: it makes them flushes.

The host answers with completion packets. SINT2's interrupt swaps each
word of the event flags (relids below 256) to zero and reads the host's
ring of every signalled controller; a completion's transaction id names
its slot (1-32) or the one synchronous request (0x10000, used by
`vmbus_init` alone). A request succeeds when the SCSI status is GOOD and
the SRB status is success (or data overrun on a read); its read data is
copied out of the bounce buffer and the bio completed from the interrupt,
with the slot already free.

## Network adapters

A netvsc channel carries two protocols, one inside the other: NVS, 40-byte
messages in the channel's packets, and RNDIS, a remote network device's
messages, which NVS only points at. `netvsc_start` brings an adapter up
from `vmbus_init`:

| Step | What happens |
|---|---|
| NVS | INIT for version 6.1, 6.0, 5, 4 and 2 in turn; the NDIS configuration (frames of 1514 bytes, no features) and the NDIS version |
| Receive buffer | 1 MiB of contiguous pages, given as a GPADL and named to the host, which answers with how many pieces it cut it into |
| RNDIS | INITIALIZE; the permanent address, the link's state and speed by QUERY; the packet filter (the station's own, all multicast, broadcast) by SET |
| The interface | the first free `ethN`, registered, brought up; its IPv4 address from fw_cfg or DHCP, as any NIC's |

Any refusal, or ten seconds without an answer, is logged and leaves the
machine without that adapter and with everything else.

**Transmit.** 64 slots of one page. A frame is copied behind its 44-byte
RNDIS header into a free slot and named to the host by page number in a
GPA-direct packet whose transaction id is the slot; the host's completion
frees it. With no slot free, or no room in the ring, the frame is dropped
and counted.

**Receive.** A transfer-pages packet names pieces of the receive buffer.
Each holds an RNDIS message; a frame is copied into a fresh cluster and
handed to `netif_rx` from the interrupt, and then the packet is answered,
which gives the pieces back. The host can have at most as many pieces out
as the buffer has, so the outbound ring keeps room for that many answers
(`spare`) and transmit may not use it: an answer always fits. An adapter
whose buffer has more pieces than half the ring could answer is refused.

**Frames for others** (`promisc`, for a bridge: `netns.md`): the packet
filter once more, with NDIS's promiscuous bit. The host obeys it only for an
adapter with "MAC address spoofing" on, and without it also drops what goes
out from another address; it does not say so.

**The link** follows RNDIS's MEDIA_CONNECT and MEDIA_DISCONNECT.

**What is trusted.** The host can already read and write the whole guest,
so the checks are against mistakes, not malice: an RNDIS header is copied
out of the receive buffer before it is checked, and an offset or length
outside the piece drops the message.

Not in it: checksum and segmentation offloads, several queues
(sub-channels), jumbo frames, VLAN tags, the send buffer for small frames,
and the pass-through (SR-IOV) adapter, which the host is told not to offer.

## Not handled

- Every other channel class (offers are only logged by count).
- Hot-plug and rescinds; a channel is never closed.
- More than one CPU's SynIC: every channel interrupts the CPU `vmbus_init`
  ran on.
- Disks are not on the device model (no `struct device`, `dev` NULL).
- Protocols before 5.0 (Windows Server 2016 and older hosts).

## The acceptance test

`tools/hyperv-vmbus-test.sh` (WSL on a Hyper-V host) builds the image and
boots it through `tools/hyperv-vmx-run.sh`, whose `--disk` and `--dvd` now
put more drives on the SCSI controller. Beside the boot disk it attaches a
data disk and a CD image, each random after a marker block ("COSMOOS VMBUS
DATA"), and a scratch disk ("COSMOOS VMBUS SCRATCH"). storvsc's harness
check (`harnessCheck`, which touches only disks with a marker) logs the
FNV-1a hash of a data disk's first 4 MiB, and writes 256 KiB of the
scratch disk in four 64 KiB requests, flushes, reads back and compares.
The test passes when VMBus connects, the boot disk's ESP is found by the
partition scan, both hashes are the files' own, the CD-ROM has
2048-byte blocks, the scratch check succeeds, and the scratch VHDX,
converted back on the host, holds the written pattern.

The same run gives the VM a network adapter on the Hyper-V switch named by
`--switch` ("Default Switch", which every Windows client host has and which
answers DHCP). It passes when netvsc brings the adapter up with its link up
and DHCP gives it an address over it.

`tests/host/test_vmbus.c` runs both files, unchanged, against a simulated
Hyper-V, since no CI machine has a real one: bring-up, each refusal, each
allocation failing, transmit with the slots and the ring full, the signals
that are due and those that are not, receive with
pieces given back, malformed messages, and the link. Its host does its work
only while the driver sleeps or the test says so, and fails on a message too
short, a page the driver does not own, or a piece given back twice.
