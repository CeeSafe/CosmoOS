# A guest's WFI that does not wait, 2026-12-24

Backlog VIRT-10, and the second sighting of a boot that stopped in `guest_hvc.bin`.
Found when an AArch64 boot of PR #635 on GitHub ran into its time limit.

## Before and after

| | Before | After |
|---|---|---|
| An AArch64 boot whose test guest reaches its last `WFI` just as the host has an interrupt | never ended: the guest was in a loop with no exit | the guest waits again, and exits |
| The same in the hypervisor's own check at boot | the check failed, and the machine had no hypervisor until its next boot | the check passes |

Both are rare: it is a matter of when a tick falls. The second can happen on every
AArch64 machine that starts at EL2, not only in tests.

## The cause

`HCR_EL2.TWI` makes a guest's `WFI` an exit only if it would wait. With an interrupt
pending it is a no-op, and that can be an interrupt of the host's that has not been
taken yet. QEMU looks for interrupts between two blocks of translated code and for
pending ones when it runs a `WFI`, so one that arrives inside the `WFI`'s block does it.

`testing.md` had this, for an interrupt of the guest's own that it masks. The same is
true of the host's, and four guests and the check had code after their `WFI` that was
never meant to run:

- `guest_hvc`, `guest_mmio`, `guest_sysreg` and `guest_wfi` went into `1: b 1b`.
- The self-check's page has a `WFI` and then zeros. A zero is an undefined instruction, so
  the guest took an exception to `VBAR_EL1 + 0x200`, where it has no memory: the
  `kind 3 pc 0x200` of the two sightings.

## The change

Each goes back to its `WFI`. `guest_wfi` counts how often it went on, which its test
checks in place of a second `WFI`. `guest_uart_wfi`, whose next step says that it was
woken, waits until something was typed.

The hypervisor is as it was. A guest that waits as every kernel does, in a loop, never
noticed.

## Proof

`tools/wfi-guest-probe.py` puts 400 divisions before the `WFI`, in its block,
and runs it 2,000 times in one boot while a thread sends every CPU an interrupt each
20 us. One now falls in that block now and then.
With `--old` the guest is as it was.

## Validation

- `tools/wfi-guest-probe.py --arch aarch64`: with the change, 2,000 exits and 6 `WFI`s that
  did not wait; with `--old`, the watchdog stops the boot after 8 s without progress, as
  CI's did.
- `make test QEMU_SMP=4`, debug: passes on x86-64 (208 s) and AArch64 (260 s).
- `make host-test` on x86-64: passes.
- `scripts/check-docs.py`; `scripts/cee-share.py --gate f3364261` and `--gate origin/main`.

## Gaps

- The self-check's own failure was not made to happen: its page is one instruction long,
  so its window is much smaller. The exit that was recorded is the one that zeros give.
- No AArch64 machine but QEMU's has run it.
