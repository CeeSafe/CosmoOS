# CeeSafe port: bootfs and jitter, 2026-12-08

The porting unit's fourth PR (of five). The owner: "continue proting.
Test on mini instead of pr which causes delay to our development time."

## Scope and baseline

Branch `cee-port-3` from main at `932e95d2` (#557's merge, ceesafec
0.95.69). In scope: `kernel/core/bootfs.c`, the boot's file systems and
the resolution of `root=` from the signed command line, and
`kernel/core/jitter.c`, the entropy source of last resort: its SP 800-90B
estimator and its collector. Behaviour is unchanged.

## What changed

| C (removed) | CeeSafe | Notes |
|---|---|---|
| `kernel/core/bootfs.c` (139 lines) | `kernel/core/bootfs.cee` | `bootfs_init`'s registrations and mounts; `root=` read into a static and resolved (`boot-disk`, `PARTUUID=<guid>`, a device name) with the C's checks, order and log lines |
| `kernel/core/jitter.c` (199) | `kernel/core/jitter.cee` | The most-common-value and lag-prediction estimates in Q16, the repetition count test, the batch credit; the collector `jitter_sample` under `@cfg("!JITTER_HOST_TEST")`, its clock subtraction and walk-buffer stores wrapping as C's unsigned arithmetic did |

Supporting changes:

- `bootfs.h` declares `ramfs_fs_type` and `procfs_fs_type`, which
  `bootfs.c` declared locally; an import needs a header.
- `jitter.h` includes `arch/timer.h` outside `JITTER_HOST_TEST`, for the
  collector's `arch_clock_read`.
- `tests/host/host.mk`'s `test_jitter` links the CeeSafe runtime and the
  host panic shim, as the other ported files' tests do.
- Comments and documents that named the C files name the CeeSafe
  sources. `vfs.h`'s comment still says `bootfs.c`: that header belongs
  to the virtualization work in progress and is left to it.

## Proof

| Check | Result |
|---|---|
| `make cee-check` | PASS |
| `python3 scripts/cee-share.py --gate origin/main` | `no tree has more C to convert than origin/main` (338 lines of C removed) |
| `test_jitter` (host) | PASS |
| Differential, the estimator: `main`'s `jitter.c` against the port, built side by side on the host; 200000 inputs (random, few-valued, cycles, slow ramps, sticky runs, half-random, constant; lengths 0-4095, random cutoffs and carried RCT state), every exported function and the RCT state compared | 0 mismatches. The same harness against `main`'s C with one constant changed (2.576 → 2.575): 169510 mismatches, so it can see a difference |
| Differential, `root=`: release x86-64 boots of `main` and of the port with 13 command lines (none, `boot-disk`, `PARTUUID=` of no partition (two GUIDs), malformed; `vda`, `ahci0p0p1`, names with `=`, `/`, 17 characters; a 130-character value), the kernel's `root:` line compared | identical on all 13 |
| `make BUILD=release test-install` (root=boot-disk resolved to the installed disk and switched to; the `root=vda` fallback) | PASS (Mac, both architectures) |
| `make BUILD=release test-entropy` (AArch64's jitter-only boot: `pool seeded after 160 ms: 265 bits credited (cpu 0, firmware 0, jitter 265, devices 0)`) | PASS (Mac, both architectures) |

## Validation

On the owner's Intel Mac mini (Debian 13 under WSL, CI's toolchain), at
`257e080f`, one step per ssh call, in `scripts/matrix.sh`'s order, plus
`make BUILD=release test-install` and `test-entropy` on each
architecture (the jobs CI runs for these paths).

| Step | x86-64 | AArch64 |
|---|---|---|
| Builds: debug, release, chaos (`SCHED_CHAOS=1`), harness-break (`HARNESS_BREAK=1`) | PASS | PASS |
| `make cee-check` | PASS (both) | |
| `make host-test` | PASS (usertest-sections 34 checks) | PASS (34 checks) |
| `make fuzz` | PASS | PASS |
| `make analyze` | clean (13 baselined, 0 unexpected, 0 stale) | clean (13 baselined, 0 unexpected, 0 stale) |
| `make QEMU_SMP=1 test` | PASS 183.7 s | PASS 218.5 s |
| `make QEMU_SMP=2 test` | PASS 200.5 s | PASS 227.1 s |
| `make QEMU_SMP=4 test` | PASS 200.4 s | PASS 248.2 s |
| `make test-smp2` | PASS 197.2 s | PASS 227.5 s |
| `make test-chaos` | PASS 199.3 s | PASS 251.1 s |
| `make test-harness-retry` | PASS 202.0 s | PASS 251.0 s |
| `make BUILD=release test` | PASS 17.6 s | PASS 24.1 s |
| `make test-security` | PASS 833.5 s | PASS 1054.8 s |
| `make BUILD=release test-install` | PASS 223.0 s | PASS 325.8 s |
| `make BUILD=release test-entropy` | PASS 17.9 s | PASS 24.1 s |

On the Mac (Apple clang 21, QEMU 11.1.3): debug `make test` PASS on both
architectures (x86-64 186.2 s, AArch64 192.2 s), and the `test-install`
and `test-entropy` passes above. A first `test-install` was run by
mistake in a debug build: its self-tests unbind and re-probe the AHCI
controller, so init's device name (`ahci4p0p2`) differs from the
kernel's at `root=` time (`ahci0p0p2`) and the test's check fails. CI
runs it in release, where it passes. No budget was changed and no
assertion weakened. As the owner asked, the pull request is merged on
this validation rather than on its own CI run.

## Limits

- No boot resolves `root=PARTUUID=` to a device. The comparison meant
  to name the boot ESP's GUID, but `mkgpt.py` derives it from the ESP's
  contents, which hold the command line, so each image's GUID differs
  from the one read off the previous boot; those two command lines
  (one with a stray space from the script, which made `-x` a separate
  word) named no partition. What was compared: the GUID is parsed and
  looked up (no `-EINVAL`), and the path after a device is found is the
  one `root=vda` and `root=ahci0p0p1` take.
- The collector's timings can't be compared run to run; it was checked
  by the jitter-only boot seeding the pool, and by `random.c`'s
  unchanged use of it.
