# Directories as deep as they come

2026-12-25, branch `deep-dirs`. Backlog VFS-18 and CFS-44.

## Before and after

Before: any user could keep an installed system from starting. Seventy-two
directories, each in the one before, were enough:

    i=0; while [ $i -lt 72 ]; do mkdir d; cd -P d; i=$((i+1)); done

At every start from then on the kernel stopped with a double fault while it
checked its root. The check called itself for each directory, and the kernel's
stack of 16 KiB does not hold that many calls. Had it held them, the check
would have called the 65th a cycle, with which a root is refused.

After: the system starts, and the check finds nothing wrong.

Three more places took a tree to be shallow:

- A `ramfs`, such as `/tmp`, that is unmounted released its directories by a call
  for each. Some hundred of them stopped the kernel.
- A rename looked 40 levels up for the directory that it moves. Below that it
  let a directory be moved into itself, and the tree was lost.
- A path of more than 40 names was refused with `ELOOP`, as if it were a loop of
  links. Linux has no such limit. It follows 40 links; CosmoOS followed 8.

## How it is done

- `cosmofs_check.cee`: the walk goes down eight directories and marks what is
  below in a map, which it empties after. The map is allocated before the walk,
  like the others: a bit for each inode number.
- `ramfs.cee`: down by the first entry, up by the parent's pointer.
- `vfs_dir.cee`, `vfs_walk.cee`: no limit. A path ends, and a tree has a top.

A path is still 1023 bytes long at most, a quarter of Linux's. Programs that
go deeper do it a directory at a time (backlog VFS-19).

## Tests

- `make test-install`: a user nests a hundred directories on the installed root,
  and the next boot checks it with 0 findings; then a path through all of them.
- `lxtest`, on the running system: 400 nested directories in a `ramfs`, a path
  through them, no way to move the first into the last, and an unmount.
- `test_vfs` ("deep"): 45 levels, and a rename of the first and of the second
  into the last is `EINVAL`.
- `test_cfscheck`: its chain of 72 directories is walked to its end, with no
  cycle named. With no memory refused and without that chain, the checker
  before and after gives one digest over 6000 random filesystems.
- `tools/deep-dirs-probe.py`, with `--old` for the kernel that stops.

## Validation

On the merge of #669's branch with main at `3bea6937`:

- Whole boots on four processors: x86-64 193.7 s, ARM64 241.6 s.
- `make test-install`: x86-64 263.1 s, ARM64 514.8 s.
- `tools/deep-dirs-probe.py` on x86-64: this kernel passes, and the one before it (`--old`) stops with a double fault.
- `make host-test`, `scripts/check-docs.py`, `scripts/cee-share.py --gate origin/main`.
- `make analyze` on both architectures: nothing new.

The upgrade job in CI had come within minutes of its limit of 60, and #672's was cut off there with nothing failed: 90
now (`docs/testing/flakes.md`).
