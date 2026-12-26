# FAT and exFAT volumes: invariants

**F1. Nothing is written.** The file system has no operation that writes,
and its mounts are `MOUNT_RDONLY`.
Check: `test_fat`'s mounts all have the flag; `make test-net-login` step m
has `touch` and `rm` refused with `EROFS`.

**F2. No read is off the device or past a buffer.** Every place is computed
from numbers the mount has checked, and CeeSafe checks every index.
Check: `test_fat` and `fuzz_fat` run under ASan, over a device that fails
the test on a read past its end.

**F3. Every operation ends.** A chain is followed at most as far as a file's
size or a directory's most entries reach, and never for more steps than the
volume has clusters. A directory's `..` is the one it was found in, which was
there before it.
Check: `test_fat`, "directories in circles" and "chains that go wrong";
`fuzz_fat` climbs from every directory it reaches.

**F4. A failed operation keeps nothing.** Windows are freed on every path
and a refused mount leaves no allocation.
Check: `test_fat` makes each read and each allocation of a mount, a walk, a
listing and a page fail in turn, and counts what is left.
