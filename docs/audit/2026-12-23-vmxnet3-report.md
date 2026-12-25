# VMware's network adapter

2026-12-23, branch `vmxnet3`. Backlog DRV-28 opened.

## Before and after

| | Before | After |
|---|---|---|
| A VMware machine with the adapter VMware gives it by default | has no network; it had to be given an e1000e by hand | has `eth0`, with its address from DHCP |
| Checksums on it | | the device's, both ways |

## How it is done

`drivers/network/vmxnet3.cee` is a module in CeeSafe on the pattern of
`rtl8168.cee`: fixed DMA buffers, each frame copied once, one MSI, and a
worker for the link and for restarts. The interface is the BSDs' drivers';
Linux's was not read ([the driver](../../drivers/network/README.md)).

The device is trusted with nothing it says about its own rings. A completion
that names a descriptor past its ring's end, or a frame that was not sent, is
not followed: the worker restarts the device.

## What has not been tried

**No VMware machine has run this.** QEMU's model is another implementation of
the same interface, and the simulated device a third, written from the same
description as the driver. What VMware does beyond them is unknown here: it
offers later revisions (the driver asks for the second at most), and it
moderates interrupts, which QEMU's does not.

## Validation

`test_vmxnet3` has eighteen tests, over a device that refuses what a real one
could not run from.

The first boot found what the simulated device had not: outgoing connections
and datagrams worked, and nobody could connect. The driver padded short frames
to 60 bytes, and QEMU's device, which finishes a TCP checksum from the frame's
length, took the padding for data, so the answer to every connection request
was wrong by two. The driver leaves the padding to the device now, as the BSDs'
do, and the simulated device refuses a frame that is longer than the stack's.

- Whole boots with four CPUs under QEMU: x86-64 294.0 s, ARM64 419.6 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- `make host-test` and `make test-net-login` pass, and the guide's pages against the release image on x86-64.
- The analyser has nothing new to say on either architecture.
