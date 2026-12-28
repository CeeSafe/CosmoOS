# Exceptions that a host must see, 2026-12-28

Branch `fault-loop`, from main after `vcpu-state`. Backlog VIRT-22. Found by reading, in VIRT-5's review.

## The defect

A CPU looks at interrupts between instructions. The delivery of an exception can raise another, and for two of them that
can go on with no end and no instruction between: a #AC whose frame goes to a misaligned ring 3 stack, and a #DB whose
frame is written where a data breakpoint is. Neither backend had a guest's exceptions exit, so a guest that did this kept
the host's CPU, which took no interrupt again: no timer tick, no stop, no kill. This is the class of CVE-2015-5307 and
CVE-2015-8104. Any other exception's delivery ends: in a double and a triple fault, which exits, or in a handler.

## The decision

- #DB and #AC exit, under VMX and SVM, and go to the guest with the next entry. The run loop is as for any exit: the
  host's interrupts, a stop and a kill get in each time.
- Such an exception takes the place of an event whose delivery it cut short. An interrupt that was offered stays
  requested; a fault or a software interrupt comes again when its instruction does; an NMI is lost.
- Under VMX the exit's qualification goes to the guest's DR6 and DR7.GD is cleared, as delivery would.
- No new C: MOV to and from a debug register goes to CeeSafe, and so do two small x86 answers of `arch/hv.h`.

## What else this mends

- Under VMX a guest's DR6 did not say what its #DB was: the host keeps DR6, and nothing told it.
- Under VMX ring 3 of a guest could read and write its debug registers: the exit comes before the CPU's own check.
- Under VMX a guest with TF set and an exit in the shadow of a MOV to SS or an STI failed its next entry, which ended it.
- Under VMX any skipped instruction ended the blocking of NMIs, and an NMI that came while they were blocked was lost.
  The CPU tracks the guest's IRET now (virtual NMIs), and the APIC keeps an NMI until it can go in.
- Under VMX an interrupt window stayed asked for when the TPR came to hold the interrupt back: with IF set the guest
  then exited before every instruction and got no further.
- An event that waited for an entry outlived an INIT; an NMI took the place of one that waited.

## Tests

- `hv-guest-fault` (`guest_fault.S`). `hv-guest-nmi` (`guest_nmi.S`). `tools/guest-fault-probe.py`, and `--old`, under Hyper-V with nested VT-x.

## Validation

With ceesafec 0.95.132, on this branch over main with VIRT-5 (one word of a comment in `arch/hv.h` changed after):

- `tools/guest-fault-probe.py`, under Hyper-V with nested VT-x: PASS. `hv-guest-fault` in 97 ms: 5000 exits of one #AC, RIP
  and RSP where they were. No self-test fails.
- `--old`: PASS. `hv-guest-fault` prints "s" and `hv-guest-nmi` "NNNcabd", where the guest gets no further; nothing else
  fails.
- QEMU x86-64: 560 self-tests and the boot tests, exit 0. QEMU AArch64: 544, exit 0. The host tests: exit 0.

## Review

An independent reading found the exits sound and no way for them to fault the host. It found the INIT, the NMI, the ring 3
MOV and the failed entry above, an undefined instruction length kept, and an interrupt that waited for a tick; all are
done. A second one, of what that changed, found the lost NMI and the window; a
third, of those mends, an NMI that a halt slept through and a halt that did not wait. All are done.

## Gaps

- The freeze itself was not shown on a kernel without the fix: the machine at hand is in use, and the proof could have
  taken it down. What is shown is that the loop is real (see Validation) and that the host has its CPU in it.
- A #DB loop has no test; it exits by the same path.
- SVM's #AC has no test: QEMU's CPU checks no alignment. An AMD CPU was not at hand (VIRT-23).
- An event that waits at an INIT has no test, nor has a single step in a shadow that an EPT violation interrupts.
- An NMI that comes in an interrupt shadow, or whose delivery or IRET an EPT violation cuts short, has no test.
