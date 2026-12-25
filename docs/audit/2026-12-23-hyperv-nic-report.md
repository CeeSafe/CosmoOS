# Hyper-V's network adapter

2026-12-23, branch `hyperv-nic`. Backlog DRV-22.

## Before and after

| | Before | After |
|---|---|---|
| A Hyper-V generation-2 machine | has its disks and no network | has `eth0`, with its address from DHCP |
| `drivers/vmbus/` in the host tests | not there: only a real Hyper-V ran it | the disks and the adapter run against a simulated one |

## How it is done

`vmbus.cee` had one kind of channel, storvsc's, with rings of eight pages.
Its channels now stand apart from what uses them, and `netvsc.cee` opens one
with rings of 32 pages. The adapter's receive buffer is 256 pages, more than
one message to the host can name, so the pages go in several
([design](../drivers/vmbus/design.md#network-adapters)).

The numbers and layouts are Hyper-V's as the BSDs' drivers have them
(FreeBSD's `sys/dev/hyperv`, OpenBSD's `if_hvn.c`). Linux's was not read.

## What has not been tried

**No real Hyper-V has run this.** There is none here: the tests are against
a host written from the same descriptions as the driver, which catches a
driver that breaks its own rules, not one that has a number wrong.
`tools/hyperv-vmbus-test.sh` is the real test (WSL on a Windows machine with
Hyper-V): it now puts an adapter on the machine and looks for its address,
and it repeats the disks' checks, which matter as much, since their channel
code moved. Backlog DRV-26 stays open until it has passed.

## Validation

`test_vmbus` has eight tests: a machine without Hyper-V, bring-up, every
refusal, every allocation failing, transmit until the slots and the ring are
full, receive, malformed messages, and the link. Six faults planted in the
driver, one at a time, each fail it.

- Whole boots with four CPUs under QEMU: x86-64 197.0 s, ARM64 252.7 s. `make host-test` passes.
- `tools/udp-name-probe.py` and its `--old` pass on x86-64.
- The analyser has nothing new to say on either architecture.
