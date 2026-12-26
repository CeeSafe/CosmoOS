# Amazon's network adapter

2026-12-24, branch `ena`. Backlog DRV-32 opened.

## Before and after

| | Before | After |
|---|---|---|
| An EC2 machine of the Nitro kind, which every type since 2018 is | has its disks (NVMe) and no network | has `eth0`, with its address from DHCP |

## How it is done

`drivers/network/ena.cee` is a module in CeeSafe on the pattern of `rtl8125.cee`:
fixed DMA buffers, each frame copied once, one vector, and a worker for the link and
for restarts ([the driver](../../drivers/network/README.md)). The interface is
FreeBSD's `ena(4)`, which Amazon writes; Linux's was not read.

Two things are this driver's own:

- **Commands and events are polled.** The device can interrupt for them. Commands are
  sent only at probe and at a restart, and an event waits 100 ms at most.
- **A restart is tried until it works.** The other drivers here try once. A machine in
  a cloud can't be reached without this adapter.

The device wants to know which system runs on it. Its interface has numbers for some and
none for CosmoOS. The authors of iPXE found devices that make no queue for a number they
don't know, or for a driver whose major version isn't 2. So the driver gives Linux's
number and that version, and `CosmoOS` as the name beside them.

## How the protocol was checked

The simulated device was written from the same headers as the driver, so both could have
the same mistake. FreeBSD's own code (`ena_com.c` and `ena_eth_com.c`) was therefore
compiled in a scratch directory over that simulated device. It brought the device up, and
sent and received 300 frames, which takes each queue around once. The device refused one
thing, the order of two steps before the first event.

Its commands and the driver's are the same, word for word, but for two questions that
only FreeBSD asks: what the device offloads, and the event groups a second time.

## Faults found on the way

That comparison also showed a step the driver lacked. FreeBSD fills the table that says
which queue a received frame goes to, even for one queue, and what the table holds
otherwise is not said anywhere. The driver fills it now.

`test_ena` found one in the driver before it was committed. A device that was set up in
part gave signs of life while its queues couldn't be made, and those put off the next
try for good. They count only while the device runs.

## What has not been tried

**No machine at Amazon has run this.** What a real device does beyond FreeBSD's code is
unknown here. An installed system also finds its SSH key in a seed disk, where EC2 gives
keys over the network, and nothing here asks for them yet.

## Validation

`test_ena` has fifteen tests under the sanitizers.

- Whole boots with four CPUs under QEMU: x86-64 295.8 s, ARM64 568.8 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`, `make test-net-login`.
- x86-64's first boot shared this host with a build and another machine, and two self-tests that this change doesn't touch took too long for it (`completion-race`, `lockup-hard`). Alone it passed, which is the time above.
- The analyser has nothing new to say on either architecture.
