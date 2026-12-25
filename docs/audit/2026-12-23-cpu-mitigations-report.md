# What the kernel does about speculative execution (2026-12-23)

Backlog SEC-8, and `plan.md`'s "speculative-execution policy" before it: the
kernel had no defence against Spectre and its relatives, and said so only in
its design's list of what is absent, "the target is QEMU/TCG". It boots on real
machines now.

## What changed

- `docs/kernel/security/speculation.md` says who is assumed to attack what,
  what is done on every machine, what is done where the processor offers it,
  and what stays open. The rest of this section is its short form.
- x86-64 compiles with retpolines. The entries fence the decision about
  `swapgs` and zero the registers user mode left. A user copy is fenced after
  its range check. Leaving for user mode clears the internal buffers where
  microcode can. Going to another program refills the return stack and
  forgets the branch history. IBRS, STIBP and the history controls are on
  where they exist. A page-table entry without access holds no real address.
- AArch64 fills or clears the branch history at each entry from user mode, by
  the sequence Arm gives for the core, and asks the firmware to empty the
  predictor between programs on cores that share it.
- On both, system-call numbers and handles are masked where they index.
- The boot log says what is on and what is open on the processor it runs on.

## Decisions

- **Retpolines in every image**, though processors with enhanced or automatic
  IBRS do not need them: a kernel that patches itself for the difference is a
  larger thing, and a branch chosen at run time is what an attacker steers.
- **Zeroing and fences without a switch.** Each costs a few cycles. A switch
  for turning defences off is a second configuration to test, and nobody has
  asked for one.
- **IBPB for every change of program**, not only for programs that ask. Linux
  asks them, because the barrier takes microseconds; here nothing can ask yet
  (SEC-17), and the safe answer is the default.
- **The decision is one pure function per architecture**, so that a test can
  put real processors to it. QEMU's emulation has none of the x86 registers.
- **`VERW` in every debug build**, needed or not, so that the way out that real
  machines take is one the boot tests take.
- **No page-table isolation.** It changes every entry and the shape of every
  address space, and is a unit of its own: SEC-16. Processors that need it are
  named at boot as a warning.

## Tests

- `test_spec` (host, new): 13 x86 processors, 14 Arm cores, 200,000 random
  ones, a machine with mixed cores, two kinds of firmware.
- `scripts/check-retpoline.sh` (new, in `make analyze`): no indirect jump or
  call in the kernel or a module. It found the two hand-written ones, in
  `switch.S` and `trampoline.S`, which are returns now.
- `uaccess`, `uaccess-guard`: the masked index; a page without access keeps
  its frame.
- The boot harness requires both log lines on both architectures.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 201.0 s, ARM64 245.8 s. `make host-test` passes.
- The analyser has nothing new to say on either architecture.

## Gaps

- No part of this has run on a processor with the flaws, and no attack was
  tried. The host test shows that the right registers are chosen; the boots,
  that nothing breaks.
- What stays open is in the policy, and SEC-16 to SEC-18.
