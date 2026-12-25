# ISO 9660 volumes: invariants

**I1. Nothing is written.** The file system has no operation that writes,
and its mounts are `MOUNT_RDONLY`.
Check: `test_iso`'s mounts all have the flag; `lxext`, "disc".

**I2. No read is off the device or past a buffer.** Every place is computed
from numbers that were checked, and CeeSafe checks every index. A read into a
page begins at a block of the page and is of whole blocks, so a piece of a
file that is not whole blocks, with another after it, is refused.
Check: `test_iso` and `fuzz_ext` run under ASan, over a device that fails the
test on a read past its end; `test_iso`, "made by hand", has such a piece.

**I3. Every operation ends.** A directory is no longer than its volume, a
file's fields are in 32 places at the most, and each step up through `..`
comes nearer the root.
Check: `test_iso`, "volumes damaged at random"; `fuzz_ext` climbs from every
directory it reaches.

**I4. A name is the whole name or an error.** What the device could not read
is never taken for a field that is not there.
Check: `test_iso`, "every read and allocation fails": each failure of a read
is `EIO`, each of an allocation `ENOMEM`, and nothing is kept.
