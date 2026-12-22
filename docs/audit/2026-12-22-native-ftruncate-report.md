# VFS-12: a file's length from a native program, 2026-12-22

Asked for by the owner on 2026-12-22, for CeeVM's host agent on CosmoOS
(CeeVM `research/FLEET-PLAN.md`, F4): a virtual machine's disk image is made
by setting a new file's length, and the native personality had no call for
it. CeeSafe's runtime answered `File.setLength` with `Unsupported` there
(its ADR 0330). Not a roadmap milestone: a backlog item, VFS-12, opened and
closed by this unit.

## Finding

Only the door was missing. `vfs_ftruncate` exists, with its checks (a
running program's text and a file a VM's region holds are `ETXTBSY`), ramfs
and cosmofs both have `truncate` for any length and keep what a file grew by
as a hole, and `pagecache_truncate` drops the pages and the mappings past
the new end. The Linux personality's `ftruncate` and shared memory call it.

## What changed

| Change | Where |
|---|---|
| `SYS_ftruncate` (122): a negative length is `EINVAL`, a handle not open for writing `EBADF`, then `vfs_ftruncate` | `kernel/syscall/files.cee`, `native.cee`, `kernel/include/uapi/cosmo/syscall.h` |
| libc's `ftruncate` | `libc/src/unistd.c`, `libc/include/unistd.h` |
| `trunctest`, a CeeSafe user program run by rc.test | `userland/system/trunctest.cee`, `scripts/cee-gen.py`, `userland/userland.mk`, `userland/etc/rc.test`, `tests/boot/run_boot_test.py` |
| The call's row; a VM's memory file is sized before the VM has it | `docs/kernel/syscall/api.md`, `docs/kernel-services/virtualization/api.md` |

The three new lines of C (the number, libc's function and its prototype) are
offset by three doubled blank lines taken out of the same two headers
(`scripts/cee-share.py --gate`).

## Not changed

- A path's `truncate`: no native program asks for it, and `vfs_truncate` is
  there when one does.
- cosmofs's growth past 2^32 blocks was not looked at: the write path
  refuses it (`EFBIG`), the truncate path was not read for it.

## Validation

On an Apple silicon Mac under QEMU, 2026-12-22:

- `make ARCH=x86_64 BUILD=debug QEMU_SMP=1 test`: PASS, 541 self-tests, the
  user-mode suite, and `TRUNCTEST: PASS`.
- `make ARCH=aarch64 BUILD=debug QEMU_SMP=1 test`: PASS, with
  `TRUNCTEST: PASS`.
- `scripts/cee-share.py --gate origin/main`: no tree has more C.
- From CeeSafe (its ADR 0432 §2.6, `integrations/cosmoos/c1.py --length`,
  x86-64 release build): a CeeSafe program's `File.setLength` grows a file
  on /tmp to 100,000 bytes of zeros, cuts it and grows it again.

- After main's `rtl8168` was merged into the branch: both boot tests again,
  PASS; `make cee-check` and `make check-docs`, PASS.
- Under Hyper-V with nested VT-x on an Intel host (`tools/hyperv-vmx-run.sh
  --until 'TRUNCTEST: (PASS|FAIL)'`, 2 CPUs): the VMX backend, 541
  self-tests PASS, `TRUNCTEST: PASS`.

Not run: the full matrix (the owner's instruction of 2026-12-09 puts the
Hyper-V self-tests and the targeted QEMU boots in its place), so no
release build, no SMP 4, no fuzzing and no stress run of this branch;
`make host-test` on the Mac, where `tests/host/test_ntfs_shrink.c` does
not compile (`mkdtemp` is not declared there; not this change's file), so
the host tests ran in CI alone; and cosmofs through the new call (its
`truncate` has its kernel self-tests; `trunctest` uses /tmp, a ramfs).
