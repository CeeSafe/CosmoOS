# Names before modes: the report (2026-12-24)

Branch `exists-first`. Found by the first package build on CosmoOS run by an ordinary
user: `mkdir -p /var/lib/pkg/build/work/x` said `can't create directory '/var/':
Permission denied`.

## The defect (VFS-16)

`mkdir -p` makes each directory of a path from the top and goes on when it is told that
one is there (`EEXIST`). The kernel looked at the parent's mode first, so a user who may
not write `/` was told `EACCES` of `/var`, and BusyBox's `mkdir -p` stops at that. It
failed for every user but root on any path below a directory of root's: in their own home
too, since `/home` is the second step.

Linux looks for the name before it asks whether the directory may be written
(`filename_create`). So do `mknod`, `symlink` and `link`, and for a name that is not there
`unlink` and `rmdir`.

## What changed

`kernel-services/vfs/vfs_dir.cee`: where the mode or the mount refuses, the name is looked
for, by a caller who may search the directory. Nothing else about the calls changed: they
still look for it again under the lock they work under.

- To be made and there: `EEXIST`, on a read-only mount too.
- To be taken away and not there: `ENOENT`, except on a read-only mount, which is `EROFS`
  first, as on Linux.
- `rename` is as before.

A caller who may not search the directory still learns nothing (`EACCES`).

## Tests

- `lxcalls`, part `others`: twenty-four answers for another user, the same on Linux.
- `test_vfs`, `test_names`: the same for the kernel's calls, and a read-only mount. Its
  digest over random sessions moved, with more lookups and other errors in it.
- `tools/exists-first-probe.py`: the boot test with the fix, and with `--old`.

## Validation

- `tools/exists-first-probe.py`, QEMU TCG, 4 CPUs: PASS on x86-64 and AArch64, and PASS
  with `--old` on both, where the part stops at `mkdir` of a directory that is there.
- `make host-test` (x86-64, ASan and UBSan): PASS.
- The probe's boot is the whole of `make test` on each architecture.
