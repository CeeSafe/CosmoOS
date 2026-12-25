# Intel's server and 2.5-gigabit adapters

2026-12-23, branch `igb`. Backlog DRV-29 opened.

## Before and after

| | Before | After |
|---|---|---|
| A machine whose network is Intel's 82576, 82580, I350, I210, I211, I225 or I226 | has none: `e1000e` drives the family before them | has `eth0`, with its address from DHCP |
| Checksums on it | | the device's, both ways |

## How it is done

`drivers/network/igb.cee` is one module in CeeSafe for both of the families
that FreeBSD drives apart (`igb`, `igc`): what this driver uses of them is the
same, but for the reset, the PHY's address and the way 2500 Mb/s is offered.
Its shape is `vmxnet3.cee`'s. The interface is the BSDs' drivers'; Linux's were
not read ([the driver](../../drivers/network/README.md)).

Only twisted-pair ports are taken. A port of the same adapters wired to a
fibre module, a backplane or an SGMII PHY needs a bring-up of its own, and is
refused with a line that says so, before anything is written to it.

## What has not been tried

**No real adapter has run this.** QEMU models the 82576, and the simulated
device was written from the same description as the driver, so neither proves
the parts only the later adapters have: the PHY's power management, the
semaphore against real firmware, 2500 Mb/s. The BSDs also repair an I210 whose
PLL does not start after a reset, on boards with bad settings; this driver
does not.

## Validation

`test_igb` has sixteen tests, over a device that is each of the 27 adapters
and refuses what a real one could not run from. Four faults put into the
driver on purpose (a frame's rest taken for a frame, a receive descriptor
never given, one given back unwritten, a reset with interrupts on) each fail
it.

Its first boot failed as `vmxnet3`'s had, and for the same reason: short frames
padded by the driver, which QEMU's device then counts into the checksum. The
driver pads to the 17 bytes that the device needs and the device does the rest.

- Whole boots with four CPUs under QEMU: x86-64 286.2 s, ARM64 390.4 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- `make host-test` and `make test-net-login` pass.
- The analyser has nothing new to say on either architecture.
