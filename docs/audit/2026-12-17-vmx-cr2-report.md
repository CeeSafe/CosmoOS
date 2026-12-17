# VMX: the guest's CR2 is the guest's, 2026-12-17

Windows 11 Setup under CeeVM's cosmoengine on VT-x died at random with
0xC0000005 (access violation), most often as it began to lay down its
image.

## The cause

VT-x has no VMCS field for CR2, and no entry or exit touches it. The VMX
backend carried none either: a guest ran with whatever the host's last
page fault had left in the register. When an interrupt came between a
guest's page fault and its handler's read of CR2, and the host took a
page fault of its own before the guest ran again, the guest read the
host's address.

Two of Setup's own minidumps show it. In each, the address Windows was
given is not the one the faulting instruction used, and lies in
CosmoOS's user mappings (from `USER_MMAP_BASE`, 0x100000000000):

| Where | The instruction's address | The address reported |
|---|---|---|
| laptop, bare metal | 0x21F4EB59018 | 0x1012354F0000 |
| mini, Hyper-V's nested VT-x (ntdll+0xd1d32, `mov eax, [rdx+0xc]`) | 0x2459C96104C | 0x1047B9D31000 |

SVM is not affected: the VMCB has a CR2 field (`save.cr2`).

## Scope and baseline

Branch `vmx-cr2` from main at `691a4180` (#588).

## What changed

| Change | Where |
|---|---|
| The run stub loads the guest's CR2 before the entry and reads it back after the exit, with interrupts off | `kernel/arch/x86_64/vmx_run.S` |
| CR2 moves from `struct vmx_state`, where nothing loaded it, to `struct vmx_gprs`, which the stub carries; the state calls read and write it there | `kernel/arch/x86_64/vmx.c` |
| `hv-guest-dr` also runs a guest that writes CR2 and then reads it: its owner must see the first value, and the guest the one its owner wrote | `hvtest_x86.cee`, `tests/hv/x86_64/guest_cr2.S` |
| Design and testing docs | `docs/kernel-services/virtualization/` |

## Tests

All on the mini. The full matrix and a `--old` probe were not run; the
owner asked for targeted runs on Hyper-V instead. The probe's place is
taken by the second row: the same tests with main's `vmx.c` and
`vmx_run.S`.

| Run | Result |
|---|---|
| `hv-guest-dr`, nested KVM (VMX), 2 CPUs, with the fix | ok |
| The same, with main's `vmx.c` and `vmx_run.S` | FAIL: "the owner does not read the CR2 the guest wrote" |
| Self-tests at `fabc9f1f`, Hyper-V (VMX), 4 CPUs | 498 ok, `hv-guest-dr` and the other `hv-*` tests among them; `objects` fails; the user suite stops at `dup2(d, 64)` |
| The same on main, `691a4180` | 498 ok; the same two failures |
| `make test` at `fabc9f1f`, QEMU (SVM), `QEMU_SMP=2` | 498 ok, `hv-guest-dr` among them; the same two failures |
| The same on main, `691a4180` | 498 ok; the same two failures |
| Windows 11 Setup to its restart, without the fix in the kernel (the four runs with the same guest, network and I/O thread as the next row; two earlier ones without the network: one clean, one 0xC0000005) | 1 of 4; the others: 0xC0000005 (the dump above), "Windows cannot install required files" (0x800701E7) and a freeze, the last two unexplained |
| The same with the fix | 3 of 3 |
| The first of those disks, booted | Windows restarts once and reaches its first-run setup |

The two failures common to both branches are main's since #584 (TEST-34).
Because of them no boot here prints `SELFTEST: PASS`.

`scripts/cee-share.py --gate origin/main`: no tree has more C to convert
than main.

## Not done

- AArch64 was not booted: the change is in x86-64 files only.
- An NMI between the exit and the stub's read of CR2 whose handler took a
  page fault would still lose the guest's value; NMI handlers must not
  fault.
