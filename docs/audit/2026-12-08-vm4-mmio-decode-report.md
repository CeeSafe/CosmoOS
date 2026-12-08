# Roadmap 2.0 VM4, first PR: x86 MMIO exits described in the kernel, 2026-12-08

VM4 is the x86 guest platform: what a stock x86 guest kernel needs of the
machine, the local APIC and its TSC-deadline timer in the kernel and the
rest in CeeVM's engine (the owner's split, 2026-12-07), until a Linux
guest boots to a shell. VM3 found the first gap: an x86 MMIO exit says
the address and the direction, nothing else, so no device in the kernel
could take one and the engine would have to decode every instruction
itself. This PR makes the kernel describe them, once, for both.

## Scope and baseline

Branch `vm4-mmio-decode` from main at `d7dd0bf7` (#558). The design is
`design.md`'s "The x86 guest platform (roadmap 2.0 VM4)", §1 and §2,
written before the code. New code is CeeSafe.

## What was added

| Piece | Where |
|---|---|
| The instruction fetch: bytes at a linear address through the guest's own paging (none, 32-bit, PAE, 4-level), stopping at the first unreachable byte | `strio.cee`, its walk exported as `hv_x86_read_linear` |
| The decoder: MOV r/m,r and r,r/m (88-8B), MOV r/m,imm (C6/C7 /0), MOV with a memory offset (A0-A3), MOVZX, MOVSX; the 66, 67, segment, LOCK and REX prefixes; 16-, 32- and 64-bit ModRM, SIB, displacements, RIP-relative | `mmiodec.cee` (`hv_x86_decode`) |
| The run loop's call: an `HV_EXIT_MMIO` with size 0 on x86-64 is decoded before the kernel devices and the owner see it; a decoded direction that disagrees with the fault's leaves it undecoded | `mmiodec.cee` (`hv_x86_mmio_decode`), `vcpu.c` |
| A read completed by x86's rules: 8- and 16-bit destinations keep the rest of the register (AH..BH bits 15:8), 32-bit clears the upper half, 64-bit whole; MOVSX sign-extends | `mmiodec.cee` (`hv_x86_mmio_load`), called from `hv_mmio_complete_read` |
| `dst`, the destination's width, beside `size` in the exit and the pending completion; `struct hv_exit_mmio` named so CeeSafe can import it | `arch/hv.h`, `kernel/hv.h` |

The uapi is unchanged in layout: an x86 exit now has `size` 1/2/4/8,
`value` for a write, `reg` in x86's numbering (16-19 AH..BH, 31 none),
`sse` for MOVSX and `sf` for a 64-bit destination. An owner that sets the
registers itself still cancels the completion, so an owner written for
size-0 exits (`hv-guest-pm`'s, which steps over the instruction with
`vcpu_set_regs`) works unchanged.

## Tests

`hv-guest-mmio` (`hvtest_x86.cee`, `guest_mmio.S`; `testing.md`):

- the decoder alone on 26 encodings in the three modes, each checked
  against clang's assembler for the 64-bit forms: every form, REX.R and
  REX.W, SIL against AH, SIB and RIP-relative, the 16-bit ModRM, `67`
  in each mode, and five that must stay undecoded (REP MOVSD, OR, a
  register operand, a cut-short instruction, `40` as INC in 32-bit
  code). It runs without a backend too.
- a 32-bit guest running from linear 0x400000, which only its own paging
  maps to its code: seven MOVs to a kernel device at 0x10000000 complete
  with no exit (the device records a register's and an immediate's
  write with their sizes; reads land in EBX, CX, DH, by MOVSX and by
  MOVZX as the guest checks them), a read and a write at 0x20000000
  reach the owner described and the owner's answer lands in EAX, and an
  `OR` reaches it with size 0. Console `abcdefgh`.

## Results

| Where | Result |
|---|---|
| The owner's Mac mini (Windows 11, WSL Debian 13: clang 19.1.7, QEMU 10.0.13, CI's packages), `scripts/matrix.sh` at `4465d5a5`, ceesafec 0.95.69 | `matrix: PASS`, all 35 steps: the eight builds, `cee-check`, `host-test`, `fuzz` and `analyze` (clean, 13 baselined, 0 unexpected) on both architectures, and every boot: x86-64 `QEMU_SMP=1/2/4` 183.8/192.9/197.7 s, `test-smp2` 196.4, `test-chaos` 198.0, `test-harness-retry` 197.4, release 17.8; AArch64 218.7/231.2/259.1, 229.9, 253.3, 258.7, 24.7 |
| The same machine under Hyper-V with nested VT-x (i7-8700B), `tools/hyperv-vmx-run.sh` | backend vmx, nested paging; `SELFTEST: PASS (538 tests)`, the 21 `hv-*` self-tests among them, `hv-guest-mmio` ok |
| The Mac (QEMU 11.1.3, nested SVM under TCG), `make ARCH=x86_64 test` before the `itimer` port | PASS in 193.5 s, `hv-guest-mmio` ok |

So the decoder ran on both x86 backends: SVM (QEMU) and VMX (Hyper-V).

## The CeeSafe rule's offset

This PR's C: +3 lines in `kernel/` (the self-test's table entry and
prototype, `dst` in `struct hv_exit`) and, in `kernel-services/`, the run
loop's decode call, the x86 completion branch and four prototypes. They
are offset by two ports, the same exports and behaviour:

- `vcpu_emulate_msr` (`vcpu.c`) becomes `msr.cee`, where VM4's x2APIC and
  TSC_DEADLINE MSRs will go; `kernel-services/`: 7835 -> 7793 lines of C.
- `kernel/process/itimer.c` becomes `itimer.cee` (ITIMER_REAL, agreed with
  the porting unit, which does not have it); `kernel/`: 90439 -> 90358.

`scripts/cee-share.py --gate origin/main`: no tree has more C to convert
than main.

## Not done

- A fault on the guest's own page-table walk is decoded as if it were the
  instruction's operand (backlog VIRT-12); only page tables in MMIO meet it.
- String moves, read-modify-writes and SSE moves to MMIO stay the owner's,
  undecoded. Linux's MMIO accessors are MOVs; `memcpy_toio` on x86 is
  `REP MOVS`, which no VM4 device needs.
- The local APIC and the TSC-deadline timer: VM4's next PR.
