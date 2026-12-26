# Google's network adapter

2026-12-24, branch `gve`. Backlog DRV-33 opened.

## Before and after

| | Before | After |
|---|---|---|
| A Google Cloud machine of a type that has only gVNIC: the newer ones, and all with an Arm processor | no network | has `eth0`, with its address from DHCP |

With `vmxnet3` and `ena`, the adapters that VMware, Amazon and Google give a machine in
place of a virtio one have a driver now.

## How it is done

`drivers/network/gve.cee` is a module in CeeSafe on the pattern of `ena.cee`: fixed DMA
buffers, each frame copied once, a worker for the link and for restarts, and a restart
that is tried until it works ([the driver](../../drivers/network/README.md)). The
interface is FreeBSD's `gve(4)`, which Google writes; Linux's was not read.

The device has three ways to pass frames, and which of them a machine offers depends on
its type. All three are in the driver, since a type with one that is missing would have
no network. They share everything but the descriptors.

The memory is what the device asks for. `GQI`, the older kind, wants a buffer for each
entry of its receive queue, each in its own page. That is 4 MiB for the usual 1,024.

## How the protocol was checked

The simulated device was written from the same headers as the driver, so both could have
the same mistake. FreeBSD's own files (`gve_adminq.c`, `gve_tx.c`, `gve_tx_dqo.c`,
`gve_rx.c` and `gve_rx_dqo.c`) were therefore compiled in a scratch directory over that
simulated device, with stand-ins for its kernel. In each format it brought the device
up, and sent and received 1,500 frames of 14 to 1,514 bytes.

The commands and the descriptors are the same, but for three things:

- With `DQO` and page lists FreeBSD registers 512 and 2,048 pages. This driver registers
  the 64 and 128 that it uses. What a device that wants more would do is unknown here.
- With `DQO` FreeBSD posts as many receive buffers as fit, and this driver 256.
- With `GQI` FreeBSD's transmit buffer is a ring of bytes. A frame at its end takes three
  descriptors, and a second descriptor keeps what an earlier one left in fields that
  mean nothing there. Here a frame has its own buffer, and those fields are 0.

## Tests that were tested

Four faults were put into the driver, one at a time. The tests found three. The fourth
took away the second look that `GQI` needs after its interrupt is let back in, without
which the last frame of a burst can wait 100 ms. `test_gve` has that case now.

## What has not been tried

**No machine at Google has run this.** What a real device does beyond FreeBSD's code is
unknown here. An installed system also finds its SSH key in a seed disk, where Google
gives keys over the network, and nothing here asks for them yet.

## Validation

`test_gve` has fourteen tests under the sanitizers, each in the three formats.

- Whole boots with four CPUs under QEMU: x86-64 264.7 s, ARM64 351.0 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`, `make test-net-login`.
- The analyser has nothing new to say on either architecture.
