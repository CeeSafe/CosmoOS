# CeeSafe port: the LZ4 compressor and /dev/rtc0, 2026-12-08

The porting unit's fifth and last PR. The owner: "continue proting. Test on
mini instead of pr which causes delay to our development time."

## Scope and baseline

Branch `cee-port-4` from main at `3e45b973` (#559's merge; first cut from `d7dd0bf7`, #558's, and rebased). In scope:

- `kernel/core/lz4.c`, the LZ4 block compressor cosmofs uses. The
  decoder was already CeeSafe (`lz4_decode.cee`, SA5), so with this
  change all of LZ4 is CeeSafe.
- `kernel/timer/rtcdev.c`, `/dev/rtc0`. Its `RTC_SET_TIME` takes a
  struct rtc_time from user space.

Behaviour is unchanged. Out of scope, recorded: a fourth sighting of a
known flake on main (below).

## What changed

| C (removed) | CeeSafe | Notes |
|---|---|---|
| `kernel/core/lz4.c` (141 lines) | `kernel/core/lz4.cee` | Safe code over slices: positions as indices, the C's steps in the C's order, every write checked against the output's capacity, 0 when it does not fit. `unsafe` only in `lz4_compress`, where lz4.h's pointers become slices. The match table is taken as a sub-slice of exactly 4096 entries. Four bytes are read with `ByteOrder.readU32LE`. The match is measured over two slices of one length. |
| `kernel/timer/rtcdev.c` (133) | `kernel/timer/rtcdev.cee` | `RTC_RD_TIME` and `RTC_SET_TIME`. struct rtc_time is a `[i32; 9]`, so its 36-byte layout is the C's by construction. A set's fields are checked in safe code, in the C's order, before any of them reaches `arch_rtc_write_epoch`. The ops table (read, write and ioctl) and `rtcdev_init` keep the C's log lines. |

Supporting changes:

- Comments and documents now name the CeeSafe sources: `lz4.h`,
  `lz4_decode.cee`, `docs/kernel/timer/design.md` and
  `docs/roadmap-2.0.md`. The roadmap's SA5 paragraph also records the
  compressor's benchmark and the owner's acceptance of it.
- `vfs.h`'s comment still says `rtcdev.c`: that header belongs to the
  virtualization work in progress and is left to it.
- `docs/testing/flakes.md`: the fourth sighting of `lxpty` check 35.

## Proof

| Check | Result |
|---|---|
| `make cee-check` | PASS |
| `python3 scripts/cee-share.py --gate origin/main` | `no tree has more C to convert than origin/main` |
| `test_lz4` (host) | PASS. The digest `0xcd72ee02e42e9ec3` over 20000 rounds (compressed lengths and what decodes from them) is unchanged. |
| `make fuzz` (`fuzz_lz4` now links the ported compressor) | PASS |
| LZ4 differential: `main`'s `lz4.c` against the port, built side by side on the host with ASan and UBSan. 200000 inputs of eight shapes (random, few-valued, cycles, one run, text, runs, a repeat more than 65535 bytes back, half random), lengths 0-200000. A third of them get an output capacity drawn below the bound. | Every case compared the return value, the whole output buffer (pre-filled, so a partial write on overflow is compared too) and the match table afterwards: 0 mismatches. 164905 fitted, and each decoded back to its input. Against `main`'s C with `LZ4_LAST_LITERALS` 5 → 6: 86143 mismatches, so the harness can see a difference. |
| rtc differential: `main`'s `rtcdev.c` against the port through the ops table each registers, against stubs for the clock, credentials, user copies, `ramfs_mkchr` and `klog`. 1000000 ioctls: `RTC_RD_TIME` over epochs from 0 to 2^64 (including invalid dates); `RTC_SET_TIME` with every field at and beyond its bounds (`INT32_MIN`, 0, 11, 12, 23, 24, 28-32, 59, 60, 69, 70, `INT32_MAX`, ...); the privilege missing, user copies faulting, the clock refusing; unknown request numbers. Init with no RTC and with `ramfs_mkchr` failing. | Each case compared the return value, the bytes copied to the user (one word past struct rtc_time included), whether and what the clock was written, and the log: 0 mismatches. 52693 sets reached the clock and 398060 were refused with -EINVAL. Against `main`'s C with the seconds bound 59 → 60: 548 mismatches. |
| `make BUILD=release test-net-login` (`hwclock -w` refused without `sys_admin`, then `date -s`, `hwclock -w` and a reboot as root, and `hwclock -u` reading the RTC back) | PASS on the Mac: x86-64 89.1 s, AArch64 100.7 s |

### The compressor's speed

Roadmap-2.0 rule 5 asks for a port within 5% of the C, or the owner's
acceptance with the numbers recorded. The measurement: 4 KiB blocks
(cosmofs's block size), the median of nine alternated runs, clang -O2,
ns per block:

| Data | arm64, C | arm64, CeeSafe | arm64 ratio | x86-64 (Rosetta) ratio |
|---|---|---|---|---|
| random | 16478 | 18107 | 1.099x | 0.902x |
| text | 17369 | 19074 | 1.098x | 0.940x |
| runs | 1897 | 1937 | 1.021x | 0.967x |
| mixed | 8892 | 9390 | 1.056x | 0.935x |

An A/A run (the C against a copy of itself) agreed to within 1%. The
first port measured 1.8x on text. Three restructurings brought it down:

- `readU32LE` for the four-byte loads;
- two equal-length slices for the match;
- a fixed-length table slice, and the C's own unsigned-distance test.

None of them removes a check. The rest of the arm64 gap is not in the
checks: with the generated C's index, range and overflow checks and its
polls stripped (a diagnostic build only), it measured the same. The two
hot loops' machine code is about the same length (302 instructions
against 324). The owner accepted the slowdown (2026-12-08).

## Validation

On the owner's Intel Mac mini (Debian 13 under WSL, CI's toolchain), at
`01b451a6`, one step per ssh call, in `scripts/matrix.sh`'s order, plus
`make BUILD=release test-install`, `test-entropy` and `test-net-login` on
each architecture (`test-net-login` runs `hwclock` against `/dev/rtc0`).

The mini dropped off the network partway through. The nine steps that had
passed before the drop were kept. After the drop, `out/` was wiped, the
builds were redone, and every remaining step ran against those new builds.
The first `test-net-login` runs failed with exit 2, before the SSH stage:
the mini lacked `ssh-keygen`. After `openssh-client` was installed, both
architectures passed. Their stage `j.` reports that `date -s`,
`hwclock -w` and a reboot leave the restarted system reading the RTC's time.

| Step | x86-64 | AArch64 |
|---|---|---|
| Builds: debug, release, chaos (`SCHED_CHAOS=1`), harness-break (`HARNESS_BREAK=1`) | PASS | PASS |
| `make cee-check` | PASS (both) | |
| `make host-test` | PASS (usertest-sections 34 checks) | PASS (34 checks) |
| `make fuzz` | PASS (20000 mutations, no failure) | PASS (20000 mutations, no failure) |
| `make analyze` | clean (13 baselined, 0 unexpected, 0 stale) | clean (13 baselined, 0 unexpected, 0 stale) |
| `make QEMU_SMP=1 test` | PASS 191.1 s | PASS 218.6 s |
| `make QEMU_SMP=2 test` | PASS 197.7 s | PASS 229.5 s |
| `make QEMU_SMP=4 test` | PASS 203.1 s | PASS 251.6 s |
| `make test-smp2` | PASS 197.3 s | PASS 226.2 s |
| `make test-chaos` | PASS 198.5 s | PASS 257.7 s |
| `make test-harness-retry` | PASS 210.9 s | PASS 248.0 s |
| `make BUILD=release test` | PASS 17.7 s | PASS 23.8 s |
| `make test-security` | PASS 857.9 s | PASS 1046.8 s |
| `make BUILD=release test-install` | PASS 224.9 s | PASS 321.9 s |
| `make BUILD=release test-entropy` | PASS 17.6 s | PASS 24.1 s |
| `make BUILD=release test-net-login` | PASS 88.1 s | PASS 117.2 s |

The PR is merged on this matrix, as the owner asked ("Test on mini
instead of pr"). Branch CI runs with the `full-ci` label.

## Main's CI, and the flake recorded

At the time of writing, every CI run on main from `303f2b52` to
`d7dd0bf7` was still queued. The last finished runs:

- `e624aa6b` (#554): green.
- `bf424dc5` (#553, the ceesafec 0.95.67 pin): red in
  `entropy boots (aarch64)`, on `test-entropy`'s jitter-only boot. The
  cause is `lxpty: FAIL the session child ended early, status 8960`,
  the known check-35 flake. Its fourth sighting is in
  [flakes.md](../testing/flakes.md). It predates the jitter port (#558),
  so the port is not its cause.

## Limits

- `tools/lz4-stack-probe.py --old` reverts its fix commit on HEAD, and
  that commit changed `lz4.c`. After this port the revert no longer
  applies, so the probe runs only on a tree from before this PR. The
  fix it proved (the match table out of the kernel stack) is kept: the
  table is still the caller's `work`.
- The rtc differential stubs the clock, so it compares the date
  arithmetic and checks, not the CMOS and PL031 drivers. Those are C,
  unchanged, and `test-net-login` drives them through the port.
