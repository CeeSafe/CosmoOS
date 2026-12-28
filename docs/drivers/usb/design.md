# USB host stack: design

The subsystem `docs/audit/next-subsystem-usb.md` named, built as it said:
an xHCI host controller driver, root-hub enumeration, and USB mass
storage as the first class driver. Two modules: `xhci`
(`drivers/usb/xhci.c` and the bus-independent core `drivers/usb/usb.c`,
sharing `drivers/include/drivers/usb.h`) and `usb_storage`
(`drivers/usb/usb_storage.c`). They reach the kernel only through
exported symbols.

The report's point was less the device than the bus. Every bus the
device model had carried was flat and static; USB is the first where a
device arrives after boot, has a parent that is itself a device, and
leaves with I/O in flight. What that did to the model is recorded here
as facts, in "What the device model needed" at the end.

## The pieces and who calls whom

```text
  class driver (usb_storage)          kernel
     |  usb_control_msg / usb_bulk_msg / usb_submit          blk_register, bio_complete
     v                                                       device_register/unregister
  USB core (usb.c) ---- usb_bus ("usb"), struct usb_device, enumeration
     |  struct usb_hcd_ops: enable_device, update_ep0, configure,
     |                      disable_device, submit, cancel, reset_endpoint
     v
  xHCI (xhci.c) ------- rings, contexts, commands, the event ring, ports
     |  pci_*, dma_* (through the controller's struct device), MSI-X
     v
  controller
```

The core never touches a register and the controller driver never
parses a descriptor. The seam between them, `struct usb_hcd_ops`, is
internal to the `xhci` module today; a second host controller would
make it the module boundary.

## Objects and lifetimes

**`struct usb_hcd`** — one per controller: the controller's
`struct device *dev` (the PCI function, the only device that does DMA),
the ops, an index (`xhci0`), the number of root-hub ports and a
`port_dev[]` of the device on each. Owned by the controller driver;
lives from probe to remove.

**`struct usb_device`** — one per attached device, embedding a
`struct device` on `usb_bus`, named `usb<hcd>-<port>` (`usb0-1`), whose
`parent` is the controller's PCI device. Holds the device descriptor,
the whole configuration descriptor (raw and parsed into up to 4
interfaces of up to 8 endpoints), the speed, the root port, the HCD's
slot and per-device state. It is a kobject through its `struct device`:
`device_register` gives the bus a reference, the core keeps the
creator's, a class driver may take more. The release (`usb_device_release`)
frees it; the HCD's per-device state is freed by `disable_device`,
which runs before the release.

One `struct device` per USB device, not per interface. A class driver
binds the device through one of its interfaces (`probe` receives the
interface that matched). A composite device with two interfaces of
different classes would bind one driver and leave the other interface
unused; that is a limitation this unit accepts and names rather than
modelling interfaces as children (`docs/drivers/usb/invariants.md`, U7).

**`struct usb_request`** — a transfer: device, endpoint address, buffer
(direct-map, DMA-able), length, and on completion `actual` and
`status`. Asynchronous: `usb_submit` hands it to the HCD, which owns it
until `done(r)` runs — in interrupt context or, for events beyond the
handler's budget, on the CPU's `irqpoll/N` worker; either way not
allowed to block, the same rule as a bio's `done`. `usb_control_msg` and
`usb_bulk_msg` are the synchronous shapes over it: a heap request with
its own bounce buffer and completion, and a bounded wait
(`wait_for_completion_timeout`, which does the handshake -- S30). On
timeout the request is cancelled, which completes it, and then
`wait_for_completion` returns with the handshake; a cancel that returns
`-EIO` leaves the heap request and bounce to the HCD (see Cancel).

## The DMA rule

**Every DMA on behalf of a USB device goes through the controller's
`struct device`.** The controller is the PCI requester; the USB device
has no bus address space, no IOMMU domain and no requester id of its
own. `usb_device.dev.dma_mask` is a copy of the controller's for
information; `usb_device.dev.iommu` is NULL and stays NULL, and the DMA
API is never handed a `struct usb_device`'s device. The core exposes
`usb_dma_dev(udev)` so a class driver has one place to get the right
device from, and the storage driver's `debug_dma` provokes a fault that
the IOMMU attributes to the controller's requester id — which is the
truth, and what the `iommu-fault` test asserts.

## Enumeration

Run by the core on the HCD's port worker thread (thread context; the
worker is the only caller, so `hcd->lock` serialises it against remove).

1. The HCD reports `usb_port_connected(hcd, port, speed)` after the
   port is enabled (a USB2 port is reset first, xHCI §4.19.1.1; a USB3
   port enables itself).
2. `enable_device`: the HCD obtains a slot (`Enable Slot`), builds the
   slot and EP0 contexts (speed, root port, EP0 max packet size by
   speed: 8 for low and full, 64 for high, 512 for super) and issues
   `Address Device`. The device is now addressed and EP0 works.
3. `GET_DESCRIPTOR(device, 8)`: the real `bMaxPacketSize0`. A full-speed
   device may say 8, 16, 32 or 64; if it differs from the assumed value
   `update_ep0` (`Evaluate Context`) fixes the EP0 context before
   anything longer is read.
4. `GET_DESCRIPTOR(device, 18)`, then the configuration, chosen as the
   next section says: `GET_DESCRIPTOR(configuration, 9)` for `wTotalLength`, then the whole configuration (at most
   `USB_CONFIG_MAX` = 2048 bytes; a device whose configuration is longer
   is refused, not truncated). The parser walks the descriptor chain by
   `bLength`, refusing a length that would run past the buffer or is
   shorter than the descriptor's own header, and records interfaces and
   their endpoints up to the limits; unknown descriptor types are
   skipped by their `bLength`.
5. `configure`: the HCD adds an endpoint context for every endpoint of
   every interface's recorded setting (`Configure Endpoint`), with a
   transfer ring each. That is setting 0, or, for an interface whose
   setting 0 has no endpoints, the first later one that has: the
   controller knows the endpoints from the start, and the class driver
   selects the setting in the device (`SET_INTERFACE`) when it is ready.
   What the controller is told of an endpoint is `xhci_ep.cee`'s. An
   isochronous endpoint that sends to the host gets no context, because the
   controller sets bandwidth aside for each and a camera's could take it all,
   but for one of at most 4 bytes a packet: a player's word on its clock.
6. `SET_CONFIGURATION(bConfigurationValue)`.
7. `device_register`: the model probes the registered class drivers.
   A probe failure is the model's `DEV_FAILED`, not an enumeration
   failure; the device stays on the bus, visible and addressed.

A failure at any step logs which step and leaves the port alone until
its next status change; there is no retry loop, because a device that
fails enumeration the same way twice a second would fill the log with
one fact.

### Choosing a configuration

`usb_config.cee`. Nearly every device has one configuration, and it is
used. Some have a maker's own protocol, or Microsoft's RNDIS, as the first
and a standard class as the second: Realtek's network adapters do, and
QEMU's `usb-net`. When the first configuration begins with an interface of
class `ff` or with RNDIS (it goes by three names), the later ones are read
in turn, at most eight in all, and the first that begins otherwise is used.
Linux chooses the same way. When none does, the first is used, and a later
one that cannot be read or does not parse is passed over. No class driver
here speaks a maker's protocol; one that did would match by vendor and
product, and this rule would have to ask it first.

### Disconnect

**Disconnect** is the reverse, in this order: `udev->gone` is set so any
new submit fails `-ENODEV`; `device_unregister` runs the class driver's
`remove` (which for storage is `blk_unregister`, waiting for submits in
progress) while EP0 and the rings still exist, so a driver that wants to
send a last request may; then `disable_device` stops every endpoint,
`Disable Slot`s, and completes every request still on a ring with
`-ENODEV` — nothing is left waiting for a device that is not coming
back; then the creator's reference is dropped and the release frees the
memory once every holder is gone.

**Controller removal** with devices attached disconnects every port
first, then tears the controller down. The model does not cascade a
parent's removal to its children (`device_unregister` knows nothing of
children); the bus does it, in the order above, which is the order the
hardware needs anyway (a slot cannot be disabled after the controller is
reset). See "What the device model needed".

## xHCI (`xhci.c`, written to xHCI 1.2)

**Binding**: PCI class `0c/03` (serial bus, USB) with `prog_if` `0x30`
checked in probe; a UHCI, OHCI or EHCI function is refused with
`-ENODEV` and the model records it as `DEV_FAILED` — there is no driver
for those and, per §60, there will not be one. Both QEMU models
(`qemu-xhci` 1b36:000d, `nec-usb-xhci` 1033:0194) bind by class; no
vendor id is named in the table.

**Bring-up** (§4.2): map BAR0; `CAPLENGTH` locates the operational
registers, `RTSOFF` the runtime registers, `DBOFF` the doorbells;
`HCSPARAMS1` gives slots, interrupters and ports; `HCCPARAMS1.AC64`
decides `dma_set_mask(64)` or 32, `HCCPARAMS1.CSZ` the context size
(32 or 64 bytes). Stop (`USBCMD.RS` clear, wait `USBSTS.HCH`), reset
(`USBCMD.HCRST`, wait for it and `USBSTS.CNR` to clear, 1 s bound).
Then `CONFIG.MaxSlotsEn`, the device context base address array
(`DCBAAP`; one page holds 256 entries), the command ring (`CRCR` with
`RCS`), scratchpad buffers as `HCSPARAMS2` demands (array at
`DCBAA[0]`, one buffer per entry of the controller's `PAGESIZE`), one
interrupter (`ERSTSZ` 1, `ERSTBA`, `ERDP`, `IMAN.IE`), one MSI-X vector
on CPU 0 (MSI if the function has no MSI-X; no INTx path), and
`USBCMD = RS | INTE | HSEE`.

**Rings** (`struct xhci_ring`): one page of 256 16-byte TRBs, the last
a Link TRB back to the first with Toggle Cycle. A producer cycle bit; a
TRB is the controller's when its cycle bit equals the ring's. A TD is
written with its first TRB's cycle bit *inverted*, the rest written,
then the first's flipped with a release fence, so the controller never
starts a TD it can see only part of. `req[i]` names the request that
owns TRB `i`, so a Transfer Event, which carries the TRB's address,
finds its request in one subtraction. The command ring is the same
structure with a single waiter.

**Contexts**: the device context (32 entries of the context size) and
one input context (33 entries) per slot, from `dma_alloc`. The slot
context carries speed, root port and "context entries"; each endpoint
context its type, max packet size, error count 3 and the ring's
dequeue pointer with the cycle state.

**Commands** are serialised by a mutex and waited for on a completion
with a 1 s bound (`wait_for_completion_timeout`, which does the completion
handshake, so the waiter never re-inits `cmdw` while the interrupt handler
is still inside `complete` -- invariant S30); a command that does not
complete marks the controller dead (`hcd->dead`): every later request
fails `-EIO` and the log says why once. The completion event carries the
command TRB's address; the waiter compares it, so a stale event for an
earlier command cannot be mistaken for the current one.

**Transfers**: a control transfer is Setup (immediate data, `TRT` by
direction), Data (`ISP`, so a short answer is reported), Status (`IOC`);
a bulk transfer is a chain of Normal TRBs, one per physically
contiguous segment of the buffer (`dma_map` per segment), `CH` on all
but the last, `ISP` on all, `IOC` on the last. The handler sums bytes
from every event that names one of the TD's TRBs (`length − residual`)
and completes the request when the event names the last TRB — the
controller generates that event after a short packet too (§4.10.1.1),
which is what makes "one completion per TD" hold. Completion codes:
Success and Short Packet are 0; Stall is `-EPIPE` and halts the
endpoint; Babble `-EOVERFLOW`; Transaction Error `-EIO`; anything else
`-EIO` with the code logged.

**Packets on time.** On an isochronous endpoint a TD is one packet, for one
interval: an Isoch TRB with `SIA`, which has the controller take it in the
first interval after the one before. Nothing is sent again, and an error does
not halt the endpoint. A packet's request may be `quiet`: its completion event
has `BEI` and raises no interrupt, so that a class driver hears of several
packets at a time. When the controller could not serve an endpoint in time it
passes over several TDs and writes one event (Missed Service Error, §4.10.3.2).
The handler therefore completes every older request of the ring first, with
`-EXDEV`, and then the one that the event names. A ring that has run dry says
so too (Ring Underrun, §4.10.3.1), and that event's pointer is not valid: QEMU's
names the place of the next TD, which can be there by the time the event is read.
`xhci_event_of_transfer` (`xhci_ep.cee`) knows the codes that are not about a
transfer, and such an event changes nothing: the next doorbell goes on.

**Cancel** (a timeout): `Stop Endpoint`, then `Set TR Dequeue Pointer`
to the ring's enqueue point, completing every request on that ring
with `-ECANCELED` (the one that timed out with `-ETIMEDOUT`). Bulk-only
transport has one exchange in flight per device, so this drops nothing
a class driver was counting on.

A request is completed, and its buffers unmapped, only after the
controller has acknowledged that it can no longer reach them (U14).
The cancel therefore escalates when an acknowledgement does not come:

1. `Stop Endpoint` (retried once) and `Set TR Dequeue Pointer`. Both
   completing is the endpoint's acknowledgement: the ring is flushed
   and the device stays usable.
2. Otherwise `Disable Slot` (retried once). Its completion means no
   event names the slot and no ring of it is fetched: the slot is
   detached (`DCBAA` entry and `slot_dev` cleared, `udev->slot = 0`),
   every ring of the device is flushed, and later submits on it fail
   with `-ENODEV`. The contexts and rings are freed by
   `disable_device` as usual.
3. Otherwise the controller is halted (`USBCMD.RS` cleared, `USBSTS.HCH`
   awaited, retried once). A halted controller performs no DMA, so the
   ring is flushed; the controller is dead from then on, and every later
   cancel on it flushes at once.
4. If HCH does not come either, the controller is dead and the request
   is **quarantined**: its TDs stay on the ring and stay mapped, a late
   Transfer Event for them is ignored, and `usb_cancel` returns `-EIO`
   without completing it. The request and every buffer it named belong
   to the HCD for the rest of the boot; the count is
   `xhci->quarantined` and a log line names the device and endpoint.

A controller already dead when the cancel starts (a command timed out,
U6) has acknowledged nothing, so its cancel begins at step 3.

`-EIO` changes what the caller may do: nothing the request points at
may be freed or reused (U10). The class drivers keep it: usb-storage
keeps the bio, its request and its CBW/CSW buffers (the bio is never
completed, so its waiter is not told a lie about its pages); usb-hid
and the hub keep the structure holding the request and its report
buffer. Each counts the leak through `usb_note_quarantine`. The
synchronous shapes cannot ask their callers to do this -- a caller's
buffer is its own -- so `usb_sync_msg` runs every synchronous transfer
on a heap request with a bounce buffer of its own, copying data in
before submit and out after a completion; on `-EIO` it leaks the heap
request and bounce, and the caller's buffer was never device-visible.

**Halt recovery** (`usb_clear_halt`): `Reset Endpoint`, `Set TR
Dequeue` past the halted TD (its request completed `-EPIPE` by the
event that halted it; anything behind it `-ECANCELED`), then the class
request `CLEAR_FEATURE(ENDPOINT_HALT)` to the device. The order is the
specification's (§4.6.8): the controller's view of the endpoint is
reset before the device's. An endpoint that turns out not to be halted
answers `Reset Endpoint` with Context State; it is then stopped before
its dequeue pointer is moved, because `Set TR Dequeue` refuses a
running endpoint.

**The interrupt handler** acknowledges `USBSTS.EINT` and `IMAN.IP`,
drains the event ring until the next TRB's cycle bit is not the
consumer's, and writes `ERDP` with `EHB`. Per event: a Command
Completion wakes the waiter with the code and slot; a Transfer Event
finds the request through the ring and completes it as above, calling
`done` in interrupt context (past IRQ_POLL_BUDGET events, on the
irqpoll worker, with EHB left set until it catches up); a Port Status Change sets a flag and wakes
the port worker; a Host Controller Event marks the controller dead.

**The port worker** (`xhci/<n>`, one thread per controller) scans every
port: clears the change bits it saw (write-one-to-clear), and compares
`CCS` with the device it has for the port. Connected and absent: reset
if the port is not yet enabled (USB2), wait for `PRC`, read the speed,
`usb_port_connected`. Disconnected and present: `usb_port_disconnected`.
The worker's first pass runs as soon as it starts (after waiting up to
200 ms for a port to report a change, so devices present at boot are
seen), and the module's init waits for that first pass before it
returns, so the boot's devices are on the bus before the next module
loads and before the self-tests run; after that only a Port Status
Change Event wakes it. Enumeration cannot run inside the PCI probe:
probe holds the device model's lock, and registering the USB device
needs it — which is why the worker exists at all, and why the wait is
in the module's init and not in probe.

**Device disable** (`xhci_disable_device`): stop each endpoint that still
has queued TRBs, then issue Disable Slot. Each command gets one retry.
If either still fails, the USB device is detached from software event
routing but its DCBAA context, rings, and backing allocations remain
valid; a controller that did not acknowledge a stop may still own them.
The command failures are exercised with a synthetic command ring by
`xhci-disable-ack`.

**Removal** (`xhci_remove`): disconnect every port, stop the worker,
clear `USBCMD.RS` and wait for `USBSTS.HCH`, retrying once. Then release
the vector, wait for the IRQ and deferred poll to retire, and free every
ring and context. If HCH does not assert after the retry, keep the
controller structure, BAR mapping, rings, contexts, and scratch DMA
allocated; the PCI function may still be bus mastering. The bound driver
data remains as a tombstone so the function cannot be probed a second
time while the old controller may still own memory.

## USB mass storage (`usb_storage.c`)

Interface class 08, subclass 06 (SCSI transparent command set),
protocol 50 (bulk-only transport, "BOT"). One bulk IN and one bulk OUT
endpoint. Per exchange: a 31-byte Command Block Wrapper out, data in or
out, a 13-byte Command Status Wrapper in; the CSW's tag must match the
CBW's and its status byte says pass, fail or phase error.

Bring-up on probe: `INQUIRY` (vendor, product, revision for the log);
`TEST UNIT READY` up to 5 times 100 ms apart (a fresh device answers
`NOT READY`/`UNIT ATTENTION` first; `REQUEST SENSE` clears it);
`READ CAPACITY (10)` for the last LBA and block size (512 to 4096
accepted; anything else refused); `MODE SENSE (6)` for the write-protect
bit, tolerated if the device refuses it (many do). Then a
`struct blkdev` registered under the prefix `sd` with `sector_size`,
`capacity`, `max_sectors` for 256 KiB a command (`USBS_MAX_BYTES` over the
sector size), `max_segments` from what one TD can chain (`XHCI_TD_MAX`),
`timeout_ns` 10 s.

The data path is asynchronous and serial: `submit` refuses with
`-EAGAIN` while an exchange is in flight (the block layer keeps order
in its pending list and resubmits), else builds the CBW and submits the
three requests as a chain — each request's `done` submits the next, in
interrupt context, and the CSW's `done` completes the bio. Nothing
sleeps on the I/O path and no thread is parked per request. `BIO_FLUSH`
is `SYNCHRONIZE CACHE (10)`.

`timeout` (the block layer's thread) runs bulk-only mass storage reset
recovery (BOT §5.3.4): cancel whatever is in flight, the class request
`Bulk-Only Mass Storage Reset`, clear both endpoints' halts, and
complete the victim `-ETIMEDOUT`. The exchange slot stays taken for the
whole of it (`recovering`): cancelling runs the transfer's callback,
which would otherwise free the slot, and a bio submitted from another
CPU then would start an exchange on endpoints being reset and be
forgotten by the recovery's tail. A CSW with a phase error runs the
same recovery. A stalled data or status phase clears the halt and reads
the CSW again, as the specification prescribes.

`remove` (disconnect or module unload): `blk_unregister` (refuses new
bios, waits for submits inside the driver), then any exchange still in
flight is completed `-EIO` — the HCD's `disable_device` will have
completed its requests `-ENODEV`, so this is the driver's own
bookkeeping — then the blkdev's creator reference is dropped.

`debug_dma`: a `READ (10)` of one block into the caller's address, so
the IOMMU fault test can make the controller DMA somewhere it may not.

## The keyboard and the mouse (`usb_hid.cee`)

One driver for a whole device. The bus gives a device to one driver, and a
wireless receiver is one device with a keyboard's interface and a mouse's, so
the driver looks at every interface itself: each keyboard and each mouse it
finds is a *port*, an interrupt IN endpoint with one `struct usb_request` that
is resubmitted from its own completion, for as long as the device is there.
The other HIDs (a volume knob, a power supply) match too, since a mouse need
not be a boot device: one with nothing in it for this driver stays bound and
does nothing, with a line that says so. The module is loaded after the other
class drivers, so that a device with a disk or a network adapter in it as well
goes to theirs.

**A keyboard** speaks the boot protocol: `SET_PROTOCOL(boot)` makes it send
eight bytes -- modifiers, a reserved byte, six keys -- whatever its report
descriptor says. `SET_IDLE(0)` asks it to report only when something changes,
which is what makes an idle keyboard free. A report is the set of keys held
right now rather than a stream of events, so a press is a key in this report
that was not in the last one. What a press sends, and the repeat of a key held
down, are the console's (`console_key_report`, docs/kernel/tty/design.md, "The
console's keys"), which every keyboard shares. A key the console has no use for
is counted and dropped.

**A mouse** speaks its own protocol. A boot report has three buttons, eight
bits of motion and no wheel, and mice have had more for as long as there has
been USB, so the driver reads the report descriptor (HID 1.11 6.2.2) and finds
in the mouse's application collection the first report with motion both ways:
where its eight buttons, its X and Y and its wheel are, of any width at any
bit, and the report's number when the device numbers its reports. The fields of
two reports may be described in turns, so each is read for by itself. Everything
else in the descriptor only counts towards where those are and how long the
longest report is. It is untrusted input: a descriptor that does not walk to
its end, nests more than four deep, or has a report of more than 256 bytes or
more than sixteen of them is refused whole. A boot mouse whose descriptor is
of no use is asked for the boot protocol instead; any other is not driven.

**A place rather than a distance.** A virtual machine offers a tablet, whose X
and Y are places, so that its pointer is where the host's is. Such a pointer is
driven when its descriptor says how far each goes (the logical least and most);
`/dev/input` is told the place as a part of the whole way, 0 to 65535, so a
program needs to know nothing of the device. Touch screens and drawing tablets
have a usage page of their own (digitizers) and are not driven.

**Who hears.** A report goes first to `/dev/input`
(`kernel-services/input/input.cee`), which takes it while a program holds the
device. Otherwise a key is bytes to the console's `tty_input` from interrupt
context, as `serial.c`'s and `pl011.c`'s are: a key from the
keyboard and a byte from a serial line arrive by the same door. Motion then goes nowhere, and is only counted.
A device pulled out with a key or a button down lets go of it, or a program
that holds `/dev/input` would think it held for ever.

**An error halts the endpoint** (a stall, a cable, a report too long), and
clearing it needs a thread. Each device has one, `usb-hid`, which waits on a
completion and so costs nothing until something goes wrong: it lets 100 ms
pass, clears the endpoint and asks again. Ten clears with no report between
them, and the port is given up with one line. The completion is made new under
the same lock that lets only one completer through, and only once a last look
finds no port waiting, so an error that arrives while the thread is at another
port is not lost. Joining the thread from `remove` is safe: it never touches
the device model (U9).

## Hubs (`usb_hub.c`)

A hub is the first device on this bus that has devices behind it, which
makes it the unit's architectural question: where does the topology
live? The answer is **the core, in three fields**: `struct usb_device`
gains a `parent` pointer, a `depth` and a `route`, and that is the whole
change (U2). The controller driver puts the route string and the
root-hub port into the slot context (§4.3.3); nothing else in the tree
-- not `struct device`, not the DMA rule, not the block layer -- knows
that hubs exist. A device's name becomes its path (`usb0-6.1`), and its
`struct device` parent is the hub rather than the controller, so the
model's children-first removal takes a subtree down in the right order
without being told about hubs either.

The driver itself: read the hub descriptor, power every port, wait
`bPwrOn2PwrGood`, and watch the status-change endpoint -- a second
interrupt endpoint, whose reports are a bitmap of ports and say nothing
about what changed. **The completion does not enumerate.** It runs in
interrupt context; every step of a port change (`GET_STATUS`, the reset,
`CLEAR_FEATURE` for each change bit, and the control transfers of
enumeration) sleeps. So the completion records the bitmap and wakes the
hub's worker thread, and the worker asks each named port what is there
now -- what is there, not what the change bits say happened, because two
changes can land between reports. The worker's first pass is every port,
since a device plugged in before the hub was driven is a change nobody
reported.

### Removal, and the two locks a hub must not wait for

A driver's `remove` runs from inside `device_unregister`, **with the
device model's lock held**, and this driver's worker registers and
unregisters devices. So `remove` may not wait for the worker: a hub
pulled out while it was enumerating would deadlock, the worker inside
`device_register` waiting for the lock `remove`'s caller holds. It is a
rule about the model, not about hubs -- a driver whose `remove` joins a
thread that touches the model has the same bug -- and it decides the
shape of everything below.

So `remove` does not join. It marks the hub stopping (under the lock the
completion resubmits under, so no request can reach the ring after the
cancel), cancels the status request, wakes the worker and returns. From
that moment the worker owns the hub's state: it drops what the driver
held of its children, frees the state, and drops the reference to the
hub's own device that it has held since probe -- so the device outlives
`remove` for exactly as long as the worker needs it. Nobody is blocked
meanwhile, and the hub's release runs a moment later, which is what
`usb-hub-unplug` waits for.

**The children go first, and the core does it.** `usb_device_left`
removes every device whose parent is the one leaving before it removes
that one, walking the bus outside the model's lock. Putting it there
rather than in the hub driver is what makes the order hold even though
`remove` cannot wait for anything: by the time the hub's own
`device_unregister` runs, its children are already gone. The teardown is
idempotent (`gone` is an atomic exchange), because the hub's worker will
also let go of the same children when it tidies up.

**And a hub's ports take no controller lock.** `hcd->lock` gives a root
port one enumeration or disconnect at a time; it is the port bookkeeping
(`port_dev[]`) that needs it, and a hub's children have none. Taking it
in `usb_hub_port_connected` would deadlock against the same `remove`
path for the same reason. What serialises a hub's enumeration against a
root port's on the same controller is the controller's own command lock,
which is where that belongs.

What a hub costs a device behind it, in the controller: the Route String
and the root port, both of which are zero for everything that came
before. A full- or low-speed device behind a *high-speed* hub also needs
that hub's transaction translator named in the slot context; that path
is written to the specification and untested, because QEMU offers only a
full-speed hub and a transaction translator belongs to a high-speed one
(`testing.md`, "Not covered").

## Network adapters (`usb_ether.cee`)

One driver for every adapter that speaks the class protocol, CDC's Ethernet
Control Model, instead of one for each maker's chip. Two interfaces make a
function: the communications interface names the station address (a string
descriptor, twelve hexadecimal digits) and says over an interrupt endpoint
when the link changes; the data interface's second setting has a bulk
endpoint each way, and a transfer on it is an Ethernet frame. The union
descriptor says which data interface it is.

**A frame ends with a short packet.** The device needs one to know where a
frame of a whole number of packets ends. The driver sends such a frame with a
zero byte after it, which Ethernet lets the receiver ignore, rather than an
empty packet, which some devices do not take. Coming in, the empty packet may
arrive as a transfer of its own, and is ignored.

**Requests.** 32 each way, with a buffer each that a frame is copied from or
into, as this tree's other adapters' drivers do. A receive request goes back
from its own completion. The shared state, under one lock, says which requests
the controller has, and `remove` sets `stopping` under the same lock, so
nothing is submitted after `remove` has begun to take them back (the
keyboard's rule). `remove` frees a request only as U10 allows: when the
controller acknowledges no stop, the requests, their buffers and the state
their completions use all stay, and are counted.

**The worker.** A thread, every 100 ms: it clears an endpoint that an error
halted (every request on it comes back first, and goes again), submits what
could not be submitted, takes back frames that a device with a link has not
taken for five seconds, and logs the link. An endpoint that halts ten times
with nothing carried in between is given up, with one line. Joining it from
`remove` is safe: it never touches the device model (U9).

**The link.** A device that says it has none refuses frames until it says
otherwise. One that never speaks of it (QEMU's) is taken to have one; `probe`
waits 300 ms for a first word, and up to a second when that was "no link", so
that DHCP's first request is not lost.

Not here: NCM, which carries several frames in a transfer and which 2.5-gigabit
adapters offer beside or instead of ECM, MBIM, RNDIS and makers' protocols;
checksum offload, which the class has none of; the multicast filter list (every
group is asked for).

## Speakers and headsets (`usb_audio.cee`)

A function of the USB Audio Class, 1.0 or 2.0. Its control interface has a
graph of units, of which the driver needs three kinds: the terminal where the
samples enter, the feature units after it (mute and volume), and in 2.0 the
clock that the terminal goes by, maybe behind a selector or a multiplier. A
streaming interface has a setting without endpoints, which is silence, and
others with one that takes samples. The driver uses the setting that the core
recorded, the first of those, and plays plain samples of 16 to 32 bits on any
number of channels: the sound is on the first two, and a device of one channel
gets the mean. A headset's microphone, a third interface, is left alone.

The device is a card of `/dev/dsp`, used as soon as it is plugged in
(`docs/drivers/audio/design.md`, "Several cards").

- **Packets.** One each interval, 1 ms at full speed and as short as 125 us at
  high speed, with as many frames as the rate has in that time. At 44100 Hz
  that is 44, and 45 every tenth time.
- **The lead.** 32 ms of packets are with the controller (30 where it takes
  240 of them), an interrupt comes for every eighth of that, and its handler
  fills what is free from the ring. A start sends silence for the lead first,
  so that from then on the ring goes by as fast as it is heard: were the lead
  filled from the ring at once, a program that has written 20 ms would be told
  that they are played. What `place` says is the byte that goes out next, and
  the 32 ms are the card's `lag`. A packet that the controller does not take,
  as when nothing can be mapped for it, goes with the next that comes back;
  when none is out, a timer tries again after 4 ms.
- **A clock of its own.** Most converters have one, which is never quite the
  computer's: at a constant number of frames their buffer would run dry or
  over every few minutes. Such a device says on an endpoint of the other
  direction how many frames an interval it wants, to a sixteen thousandth, and
  gets them. An answer that is further than an eighth from the rate that was
  set is ignored.
- **The rate.** In 1.0 the pipe takes it, once its setting is chosen. In 2.0 a
  clock does, which must not change while the pipe is there. The rates are the
  descriptors' or the clock's answer, as far as a packet has room for them. A
  clock multiplier in between is asked for its two factors, and the clock is
  set to what the multiplier makes the rate of.
- **Loudness.** The driver unmutes the device and leaves its volume as it is,
  unless that is the least it can be: then it goes to the middle. The volume
  that programs set is `dsp.cee`'s.
- **A pull.** `dsp_unregister` first, after which nothing submits, then every
  request is taken back. As for every driver here, what the controller does
  not give back is never freed (U10).

Not here: microphones; the class's version 3; other settings than the first
that takes samples, such as a device's 24 bits beside its 16; a device's volume
knob.

## The harness

`scripts/qemu-run.sh` gives both machines `-device qemu-xhci` and a
`usb-storage` device on it backed by an 8 MiB image beside the other
disks (`QEMU_USBDISK`, default `usb.img`). `QEMU_USB=0` leaves the
controller out; `QEMU_USB=nec` uses the `nec-usb-xhci` model instead,
so both device models are exercised by the chain. The boot test
requires the module to load always, and the device to enumerate and
`sda` to register when a controller is present.

## What the device model needed

Two findings, both named in advance by the report; neither changed a
kernel interface.

- **A device that does not DMA.** `struct usb_device.dev` has a
  `dma_mask` and an `iommu` field like every device, and uses neither:
  its DMA is the controller's. The DMA API keyed by `struct device` is
  the right key — it names the requester — and a bus whose devices sit
  behind a requester passes the requester. The model needed no "DMA
  parent" pointer; the bus's header has the accessor. If AHCI ports
  need the same rule, that is the moment to move it into the model.
- **Removing a parent with children.** `device_unregister` does not
  cascade, and the controller driver removes its children first
  because the hardware order requires it regardless. A model that
  cascaded would have to know the bus's order; leaving it to the bus
  was the right call, and the pattern is written down here for the next
  bus that has children.

## What is deliberately not here

- **Isochronous transfers to the host**, which a camera or a microphone
  needs, and more than one packet an interval.
- **Absolute pointers, gamepads, keyboards that refuse the boot protocol**,
  a mouse's buttons past the eighth and its sideways wheel.
- **Hubs deeper than five tiers**, which is what a route string can say
  and what USB allows; a sixth is refused with `-ELOOP`.
- **Hub port power switching, over-current recovery, and suspend.**
  Ports are powered once at probe; an over-current report is a warning
  and nothing else.
- **Streams, multiple interrupters, per-CPU event rings.** One
  interrupter on one CPU is the shape the benchmark measures; §21
  decides whether more is warranted, and nothing here needs it.
- **Power management**: no suspend, no link power management, no
  `U1`/`U2`. The controller runs until it is removed.
- **Alternate settings** other than 0, and configurations other than
  the first.
