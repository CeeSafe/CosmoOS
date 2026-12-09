# VIRT-13: VMX's registers r8-r15, and an interrupt an exit cut short (VMX and SVM), 2026-12-09

A Linux guest under CeeVM's cosmoengine on Hyper-V's nested VT-x
sometimes stopped advancing time at 1.5-2 s, about one run in three or
four (VIRT-13, filed by roadmap 2.0 VM5's fourth PR; a 5 GiB guest hit
it at 1.97 s). Its printk time stood still while driver setup went on,
then the first sleep never woke.

## The cause

VMX's register accessors (`gpr_slot` in `kernel/arch/x86_64/vmx.c`)
answered only rax..rdi; r8-r15 gave NULL, so a write was dropped and a
read gave 0. `mmiodec.cee` completes a decoded MMIO read through them,
so a read into r8-r15 never landed, and a write from one of them sent 0.
SVM's accessors had all sixteen.

Linux's `hpet_enable` reads the HPET's ID with `mov r12d, [rax]`
(`44 8b 20`). The engine answered 0x80862001 (one channel; traced at
the engine, RIP 0xffffffff8b297c44), but r12 kept what it held, and
Linux read a channel count of 1 to 32 from it: 22, 29, 8, 16, 19, 21,
32, 13 and 31 in nine boots. Channels from 24 on lie past the engine's
1 KiB HPET block, whose stray reads are all ones, FSB_INT_DEL_CAP
included. With 25 or more channels Linux reserved one such channel as a
per-CPU clock event device ("hpet: 29 channels of 1 reserved for
per-cpu timers", at the very timestamp time stopped); it never
interrupts, so the tick stopped. Every stalled boot had 25 or more
channels and every good one fewer.

The redelivery defect this branch first fixed is real but was not the
stall: with it fixed the stall still came, three boots in nine.

## Also fixed: an interrupt an exit cut short

When an exit happens while the CPU is delivering an event to the guest
-- the stack push faults, say -- VMX reports the event in the
IDT-vectoring information field, and the hypervisor must inject it again
(SDM 27.2.4). SVM's backend did this from EXITINTINFO; VMX's never read
the field, so an interrupt the kernel injected was counted as taken,
vlapic moved its vector from IRR to ISR, and the guest never ran the
handler. `hv-guest-lapic` (`R`) loses the interrupt on Hyper-V without
the fix.

## Scope and baseline

Branch `vm5-redeliver` from main at `c38bf9e8` (#569). The fixes are in
`kernel/arch/x86_64/vmx.c` (C, the backend's own); the tests are
CeeSafe.

## What changed

| Change | Where |
|---|---|
| `gpr_slot` covers r8-r15; `gpr_by_number` (the control- and debug-register exits' operand) goes through it instead of keeping a second table | `kernel/arch/x86_64/vmx.c` |
| `hv-guest-mmio` first checks the backend's registers by number, all sixteen both ways: `arch_hv_vcpu_write_gpr` against the register state, the state against `arch_hv_vcpu_read_gpr` | `hvtest_x86.cee` |
| `hv-guest-mmio`'s guest goes on in long mode, the first 64-bit test guest: r8-r15 loaded from a kernel device at every width and by MOVZX/MOVSX (r12d as Linux's `44 8b 20`), written from r14 and r10w, and the owner's read into r12d and write from r13d | `tests/hv/x86_64/guest_mmio.S`, `hvtest_x86.cee` |
| After each exit, the IDT-vectoring information: the interrupt the manager offered stays requested (not taken, so not moved to ISR); any other event is injected again with its error code and, for a software event, the instruction length | `kernel/arch/x86_64/vmx.c` |
| `hv-guest-lapic` cuts a delivery short on purpose: the owner makes the guest's stack page read-only and sends an MSI; the push exits to it, it gives the page back, and the handler must run (`R`) | `hvtest_x86.cee`, `tests/hv/x86_64/guest_lapic.S` |
| The 8259 PICs ported to CeeSafe (the CeeSafe rule's offset) | `kernel/arch/x86_64/pic.cee` |
| Design and testing docs; VIRT-13 closed | `docs/kernel-services/virtualization/`, `docs/backlog.md` |

## How it was found

1. A `vlapic_halt` diagnostic (a throwaway branch) and the guest log:
   printk time advanced in whole ticks after 1.76 s (sched_clock
   unstable), so a frozen stamp meant no tick, while code still ran.
2. The host's CPUs' TSCs agreed to 10-12 ns at boot, which ruled out a
   guest TSC stepping back on migration.
3. The stalled boots' `hpet: N channels of 1 reserved` against the good
   boots' `of 0`, and N different each boot although the engine's ID
   says one channel.
4. An engine trace of every HPET register access (a throwaway build):
   the ID read was answered correctly.
5. The guest kernel's code at that RIP, from Alpine's `vmlinuz-virt`
   (KASLR slide 0x8000000): `mov r12d, [rax]`.

## Tests

| Run | Where | Result |
|---|---|---|
| Self-tests at the register test without the fix (`7b66f94c`) | mini, Hyper-V, 4 vCPUs | `hv-guest-mmio` FAILS: "the backend's register 8 by number is not the register state's"; 540 others pass |
| Self-tests with the fix (`a704ed28`) | mini, Hyper-V, 4 vCPUs | `SELFTEST: PASS (541 tests)` |
| Self-tests with the long-mode guest (`2259125f`) | laptop, Hyper-V, 2 vCPUs | `SELFTEST: PASS (541 tests)`, `hv-guest-mmio ... ok` |
| 5 GiB Linux through OVMF (host-kept variables), 6 boots, fix | mini, Hyper-V 8 GiB | 6 of 6 to `Run /bin/sh`, no stall (before: 3 of 9 stalled) |
| The same with cosmoengine's HPET at three timers, 4 boots | mini, Hyper-V 8 GiB | 4 of 4 to `Run /bin/sh` at 3.2 s; `hpet: 3 channels of 0 reserved for per-cpu timers`, `clocksource: hpet` |
| `scripts/matrix.sh` at `2259125f` | mini, Debian WSL | builds, host tests and aarch64 boots pass; every x86_64 boot (QEMU, SVM) fails `hv-guest-lapic`: the guest shut down when the cut-short interrupt was injected again (below) |
| x86_64 boots, SMP 1 and 2, with SVM's fix (`f82a305c`) | mini, QEMU | `boot-test: PASS` at SMP 1 (224.5 s) and SMP 2 (231.3 s), `hv-guest-lapic` included |
| Self-tests with SVM's fix (`f82a305c`) | laptop, Hyper-V, 2 vCPUs | `SELFTEST: PASS (541 tests)`, `hv-guest-lapic ... ok`, `hv-guest-mmio ... ok` |
| `scripts/cee-share.py --gate origin/main` | Mac | no tree has more C to convert than main |
| `scripts/check-docs.py` | Mac | pass |

The long-mode guest's first run failed its device-write check through a
fault of its own (its progress letters went out through AL, the low byte
of its device address in RAX); its letters now keep RAX, and a failing
check logs the writes the device recorded.

Without the redelivery fix, `hv-guest-lapic` fails on the laptop
(interrupt lost); with it, it passes on both machines.

The matrix found the same check failing under SVM, in QEMU. SVM already
injected EXITINTINFO's event again, but QEMU's SVM records a hardware
interrupt cut short as an exception (`handle_even_inj` takes every
event that is not `INT n` for one), leaves V_IRQ set because it clears
it only after a delivery completes, and its VMRUN refuses an exception
above 31. The vector 0x51 went back in as an exception and the guest
shut down. SVM now does what VMX does: the offered vector stays
requested (V_IRQ set again reads as not taken), another interrupt goes
back in as an interrupt, and a vector of 32 or more counts as an
interrupt whatever the type says. Real AMD hardware, which records the
type correctly, was not available.

## The CeeSafe rule

The tests are CeeSafe. Against main, `vmx.c` gains 19 lines of C and
loses 10, offset by porting `kernel/arch/x86_64/pic.c` (74 lines) to
`pic.cee`. `scripts/cee-share.py --gate origin/main`: no tree has more
C to convert than main.

## Not done

- An EPT violation during delivery that reaches an owner (a page it
  protected, as `hv-guest-lapic` does) is still run through the MMIO
  decoder, which decodes the instruction at RIP although the access was
  the delivery's. The test keeps that instruction a register-only one,
  which the decoder leaves undescribed. Real guests' stacks are RAM,
  which no owner protects. Added to VIRT-12.
- With the ID read right, Linux sees cosmoengine's HPET as one timer
  (its `NUM_TIM_CAP` was 0, although its comment and comparators meant
  three) and, wanting two, leaves the HPET alone; it had used it only
  because of the stale r12. CeeVM's own change sets the ID to three
  timers (0x80862201); the boots with it are in the results.
