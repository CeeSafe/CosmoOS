# Main's failing checks, 2026-12-23

The owner asked for main's failing CI checks to be fixed. Backlog PKG-12,
BOOT-13, TEST-36, BUILD-14, NET-31 and TEST-29.

## Finding

CI has failed on every push to main since at least 2026-12-14. On
`a6a1da5f` (run 51133613156) ten jobs failed, for four causes:

| Jobs | Cause | Kind |
|---|---|---|
| `upgrade test`, both architectures | PKG-12: `cosmo-upgrade` cannot read a released system's ESP | defect |
| `mirror test` (x86-64) and `encrypted root test` (x86-64, `mirror be`) | BOOT-13: the loader changes which disk the next boot starts from | defect |
| `build, boot, analyze` (`build`), both architectures | TEST-36: three analyzer reports the baseline lacks | reviewed, false |
| `user guide commands`, four | TEST-36: two lines of the guide that the system no longer prints | documentation |

**PKG-12.** `cosmo-upgrade` is taken from the new release and runs on the
installed one. `blkdevs.c` split its reads and writes by this build's
`COSMO_BLKCTL_IO_MAX`. That was 32 KiB until `691a1bf0` (#582, 2026-12-14)
made it 64 KiB and `c423d30b` (2026-12-15) 256 KiB. The kernels up to
v1.1.3 refuse a command of more than 32 KiB, so the first read past that
size, the FAT's, failed:

    cosmo-upgrade: ahci0p0p1: reading the FAT: Invalid argument; nothing written

A release made from main would not have installed over any published one
with its own `cosmo-upgrade`. The refusal comes before any write.

**BOOT-13.** Since `c1a434ad` (#607, BOOT-12) the loader gives every
CosmoOS ESP on a fixed disk a boot entry, each new one first in
`BootOrder`. With a mirror's two disks the last one found went first, so
the next boot started from the other disk. If that disk had been away
during an upgrade, its ESP held the older set, and the machine went back to
it. The same held for two separate CosmoOS disks.

The test showed it by accident: it keeps no variable store, so OVMF kept
the variables on each disk's own ESP (`\NvVars`), and which disk's it read
decided the boot.

**BUILD-14**, met on the way: with GNU make 4.3 the first image built in a
fresh `out/` has no `/boot/repo`, and `cosmo-install` fails from it. The
rule that writes the archive's list expands `$(wildcard $(PKG_REPO)/*)`
before the repository is built, and make keeps the empty listing. It
stopped these tests in a new tree, so it is fixed here.

**NET-31**: `net-accept-order`, a self-test, failed now and then on two or
more CPUs and turned a boot job red. Its step for a full accept queue looked
at the first client too early in one place and too late in another. The
client is writable before the worker its flow hashes to has taken its last
ACK, and the step asked once whether that ACK was held. At the end it closed
the accepted socket and then looked for a reset at the client, which the FIN
of that close can look like. TCP itself was right in both.

**TEST-29**, open since November and not seen on CI's runners: four-CPU
AArch64 debug boots on the machine these fixes were validated on ran
`cosmofs-replay` over its 40 s bound, on every try. The mechanism is the
backlog's: `crc32c` read a byte of the data, then a word of its table, and
where the two pages share a slot of QEMU's direct-mapped software TLB each
read evicts the other's entry, twice a byte.

## What changed

| Change | Where |
|---|---|
| A command carries at most 32 KiB, which every released kernel takes | `userland/system/blkdevs.c`, `.h` |
| The loader's own volume is looked at first, and another copy's new entry goes right behind its entry: `..., behind BootXXXX in BootOrder` | `boot/uefi/boot_entry.cee`, `load_option.cee` |
| `BootOrder` with an entry behind another: four checks | `tests/host/test_load_option.c` |
| test-mirror's `esp` stage keeps one firmware variable store for all its boots, as a machine does, and on x86-64 has the second disk on the second SATA port, behind the first in the firmware's own order | `tests/boot/mirror_test.py` |
| The `alongside` stage expects the new ESP's entry behind the live disk's (QEMU's live disk is a fixed one) | `tests/boot/install_test.py` |
| The three analyzer reports, each with its reason | `tools/analysis/x86_64.json`, `aarch64.json` |
| `cosmo-install --list`'s `type=esp`; sshd's listen queue of 128 (`2ee87b53`) | `docs/guide/installing.md`, `networking.md` |
| The packages for the archive listed with `$(shell ls)` | `pkg/pkg.mk` |
| The first client's check waits for the held ACK, and its accepted socket is closed after the client has been looked at | `kernel-services/network/nettest_accept.cee` |
| `crc32c` reads its data eight bytes at a time into a register: two evictions a word where there were sixteen, and fewer reads everywhere | `kernel/core/crc32c.cee` |
| Every start within a word, every length up to 128 and every cut of it, against a checksum made a bit at a time | `tests/host/test_crypto.c` |
| Probes for the two | `tools/accept-hold-probe.py`, `crc-slot-probe.py` |
| The probe, `--case upgrade` and `--case mirror` | `tools/upgrade-mirror-probe.py` |

The analyzer reports, read against the source:

- `alx.c`, `Box.create` of its state and of its rings: the block goes to
  the caller in a `Result` returned by value, which the analyzer stops
  tracking. The same report as `virtio_rng.c`'s and `rtl8168.c`'s.
- `tcp.c`, `putKids`: a child that `killLocked` ended is put twice, for
  the state machine's reference, which `killLocked` hands back, and the
  accept queue's, which `takeKids` took over. The first put is never the
  last. The same report as `pcbWork`'s.

## Tests

On one shared machine with QEMU's own emulation, before the branch was moved
onto today's main (#614 and #616 touch none of these files): debug boots on
one, two and four CPUs, `test-smp2`, `test-chaos`, `test-harness-retry` and a
release boot, on x86-64 and AArch64, all fourteen passed. Ten of them ran
before `crc32c`'s change. The other four (AArch64's on four CPUs, chaos and
harness-retry, and x86-64's `test-smp2`) ran with it, and so did a one-CPU
debug boot on each in the probes. `make host-test` and `make fuzz` (fifteen
targets) passed. `make analyze` gives only reports that the baselines have,
on both.

`make test-install` (`install`, `alongside`) passed on x86-64, and
`test-mirror`'s `esp` stage and `test-upgrade` in the probes below.

| Probe | Fixed | `--old` |
|---|---|---|
| `upgrade-mirror-probe.py --case upgrade`, x86-64 | `test-upgrade` passes | `reading the FAT: Invalid argument; nothing written` |
| the same, AArch64 | `test-upgrade` passes | the same refusal |
| `--case mirror`, x86-64 (AAVMF keeps no variables on the ESP) | the stage passes | the next boot starts from the other disk |
| `accept-hold-probe.py`, x86-64, four CPUs | 0 of 300 rounds fail | 300 of 300 |
| the same, AArch64 | 0 of 300 | 300 of 300 |
| `crc-slot-probe.py`, x86-64: the slowest page against the median | 2.6 times | 8.5 times |
| the same, AArch64 | 2.3 times | 10.2 times |

The user guide's steps that reach the internet cannot run on that machine;
CI runs them.

## Not done

- A system on a build of main between 2026-12-20 and this fix may have a
  mirror's second disk first in its firmware's order. The loader leaves an
  entry that exists where it is, so the order stays until its owner
  changes it in the firmware's setup. No release has the defect.
- `cosmo-upgrade` still starts from any disk the firmware picks. A mirror's
  lagging ESP is named at boot (`--esp-check`), as before.
