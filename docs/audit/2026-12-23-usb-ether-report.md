# USB network adapters

2026-12-23, branch `usb-ether`. Backlog DRV-30 opened.

## Before and after

| | Before | After |
|---|---|---|
| A USB or USB-C network adapter, or a dock's, that speaks the standard class | is listed on the bus and does nothing | is `eth0`, or the next free name, with its address from DHCP |
| A device whose first configuration is its maker's own protocol and whose second is standard | is used in the first, which no driver here speaks | is used in the second |
| A laptop with no Ethernet port and Wi-Fi that has no driver | has no network | has one through such an adapter |

## How it is done

`drivers/usb/usb_ether.cee` is one driver for the class, CDC's Ethernet
Control Model, and not one for each maker's chip
([its design](../drivers/usb/design.md)). The core had two things to learn
first:

- **Choosing a configuration.** `usb.c` used the first. `usb_config.cee` passes
  over one that starts with a maker's own class or RNDIS when a later one starts
  otherwise, as Linux does; for a device with one configuration, and for one
  whose first is standard, nothing changes, the transfers included. The C that
  read the configuration is gone from `usb.c`.
- **A setting that has endpoints.** The parser recorded setting 0 of an
  interface, and a network function's data interface has none there. It now
  records the first later setting that has some. Of the 20,000 configurations of
  `test_usbdesc`, 12 are recorded differently, and each of the 12 differs only in
  an interface whose setting 0 had no endpoints, or in how many endpoints past
  the limit were dropped.

It is the first USB class driver in CeeSafe; `drivers/ceesafe/usb.cee` is the
interface the next one can use.

## What has not been tried

**No real adapter has run this.** QEMU's `usb-net` is slower than any on the
market, never halts an endpoint and says nothing of its link; the simulated
device does those things, but was written from the same specification as the
driver. An adapter that offers only CDC-NCM or its maker's protocol is still
not driven.

## Validation

`test_usb_ether` has fourteen tests under the sanitizers
([what they are](../drivers/usb/testing.md)).

- Whole boots with four CPUs under QEMU: x86-64 290.7 s, ARM64 397.4 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`, the guide's pages against the release image on x86-64.
- The analyser has nothing new to say on either architecture.
