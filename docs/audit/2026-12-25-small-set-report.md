# A boot set that fits twice

2026-12-25, branch `small-set`. Backlog PKG-13, found and closed.

## Before and after

`cosmo-upgrade` writes the new boot set beside the old one and then switches, so the boot partition
holds two at once. It is 64 MiB on every installed system, v1.0.3's too. The set has grown with
each driver and program:

| x86-64, release | Boot archive |
|---|---|
| main | 26.6 MB |
| with the units that wait behind this one | 35.3 MB: `cosmo-upgrade: boot.tar: No space left on device` |
| those, after this one | 18.3 MB |

An upgrade *to* such a release still worked, because the older set is small. The one after it would not
have, on any machine. A test that upgrades the newest system to a newer one found it.

## How it is done

Half of the archive was debug information, which nothing on the system reads: of `dmesg`'s 229 KB, 55
are the program. `mkbootarchive.py --strip` leaves the debug sections of programs and libraries out, and the
module rule does so before it signs. Symbols stay, and what was linked is in the build tree with
everything in it. The kernel of a release has gone without them since
`kernel.ship.elf`, for the same reason.

`mkimage.sh` refuses a release build whose set is above 30 MiB, so the next one to grow it that far
hears of it when building, and not from a user after a release.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 194.2 s, ARM64 233.9 s.
- The guide's pages pass against the release image on x86-64.
- Two builds, one in the tree and one from a source archive, have the same `boot.tar` on both architectures.

## Gaps

- A program that crashes on the system has no line numbers there. Nothing showed them before.
