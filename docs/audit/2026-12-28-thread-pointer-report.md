# A thread pointer that is no address, 2026-12-28

Branch `tls-base`, from main `bdb2edf4`. Backlog SEC-29. Found by reading, while VIRT-5's checks of a guest's segment
bases were reviewed: the kernel loads its own programs' the same way.

## The defect

x86-64 keeps a thread's pointer in MSR_FS_BASE, which the kernel writes on each switch to the thread. The CPU refuses an
address that is not canonical: a #GP in the kernel, and a panic. `SYS_set_tls` and `arch_prctl` checked theirs; three
calls that any program can make did not:

- `SYS_thread_create`, the `tls` of `struct cosmo_thread`;
- Linux's `clone` with `CLONE_SETTLS`, for a thread and for a fork;
- `ptrace`, where it sets registers (`SETREGS`, `SETREGSET`, `POKEUSER`): the traced thread loads the FS base as it goes on.

## The decision

- Each is checked where the value comes in, by the rule that was there: 0, or an address whose first eight bytes are in
  the program's range. The errors are the call's own: `-EFAULT`, Linux's `-EPERM` for `clone`, Linux's `-EIO` for `ptrace`.
- An inherited pointer is not checked again: it was when it was set.
- On AArch64 only `SYS_thread_create` checks, as `SYS_set_tls` does. TPIDR_EL0 takes any value, a program writes it
  itself, and Linux programs may.
- `SYS_thread_create` does not ask for `SYS_set_tls`'s alignment: programs that worked go on working.
- A debugger's floating-point image was looked at too: the kernel already clears the MXCSR bits the CPU refuses.

## Tests

- `tptest` (new, CeeSafe; `TPTEST: PASS`): `SYS_thread_create` with such pointers and everything else good, and with a
  good one.
- `lxtest` (x86-64): `clone` for a thread and for a fork. `lxtrace` (x86-64): `SETREGSET` and `POKEUSER`, and the
  traced program goes on with its own.
- `tools/thread-pointer-probe.py`, and `--old thread`, `--old clone`, `--old ptrace`, under Hyper-V: QEMU's emulated CPU
  takes any value.

## Validation

- Hyper-V with nested VT-x on an Intel i7-8700B (`tools/thread-pointer-probe.py`): fixed, 556 self-tests, `lxtest`,
  `lxtrace` and `tptest` pass. Each `--old` panics with "unhandled exception 13 (#GP general protection)", RCX c0000100
  and RDX 80000000: the write of the test's address to MSR_FS_BASE. The probe asked for the panic alone when it ran; its
  condition on RCX and RDX was added after and holds for the three logs.
- `make BUILD=debug test` in QEMU for x86-64 and AArch64: passed.
- `make host-test`: passed. `check-docs.py` and the `cee-share.py` gate pass.
- These ran before the rebase on VIRT-21, which changes nothing here; after it only the x86-64 build was made again.
- Not run: the full matrix, by the owner's rule for these units.

## Review

An independent reading traced every writer of `tls_base`, and of FS and GS, and found none left unchecked. It asked for a
probe that names the write, and for three places in the documents; all are done.

## Gaps

- `clone`'s fork and `POKEUSER` were not shown to panic on their own: the first call of each test ends the run.
- The new checks of `lxtest` and `lxtrace` were not run on Linux: that it gives `-EPERM` and `-EIO` here is from memory.
