# ext2, ext3 and ext4 volumes: invariants

**E1. Nothing is written.** The file system has no operation that writes,
and its mounts are `MOUNT_RDONLY`.
Check: `test_ext`'s mounts all have the flag; `lxext`, "refused".

**E2. No read is off the device or past a buffer.** Every place is computed
from numbers the mount has checked, and CeeSafe checks every index.
Check: `test_ext` and `fuzz_ext` run under ASan, over a device that fails the
test on a read past its end.

**E3. Every operation ends.** An extent tree's levels only go down, a
directory is no longer than its volume, the journal is gone round once, and
each step up through `..` comes nearer the root.
Check: `test_ext`, "directories in circles" and "volumes damaged at random";
`fuzz_ext` climbs from every directory it reaches.

**E4. A block is never older than the journal's last whole transaction.** A
mount that cannot know fails.
Check: `test_ext`, "ext3 with a journal to read", "ext4 with a journal to
read", "a journal that cannot be read" and "a journal made wrong", in which
either all of a transaction counts or none of it.

**E5. A failed operation keeps nothing.**
Check: `test_ext` makes each read and each allocation of a mount, a walk, a
listing, a link and a page fail in turn, and counts what is left.
