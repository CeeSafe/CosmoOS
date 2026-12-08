# CeeSafe port, user-facing ABI: the signalfd and the timer object, 2026-12-08

This is the first PR of the second porting unit. The first unit used its five PRs (#553-#560). The owner then chose
this unit's scope, "User-facing ABI": the C that takes structs or arguments from user space (`signalfd.c`,
`timerobj.c`, `ttydev.c`, `shm.c`, `native_signal.c`).

## Scope and baseline

Branch `cee-abi-1` from main at `38fdfb4f` (#560's merge). In scope:

- `kernel/io/signalfd.c`, signalfd(2)'s object. Its read drains pending signals into `signalfd_siginfo` records in
  the caller's buffer.
- `kernel/io/timerobj.c`, the timer object behind timerfd(2): settime and gettime values from user space, and an
  expiry callback in interrupt context.

Behaviour is unchanged. No out-of-scope defect was found.

## What changed

| C (removed) | CeeSafe | Notes |
|---|---|---|
| `kernel/io/signalfd.c` (217 lines) | `kernel/io/signalfd.cee` | The object's type table (read, read_undo, ready, set_nonblock, poll_wq, release), `signalfd_obj_create` and `signalfd_obj_set_mask`. A read writes its records through a slice of the buffer, as many as `len` holds, so a record cannot land past it. A record is `Ssi`, and a consumed signal `Info`. The C compiler checks both layouts against `struct lx_signalfd_siginfo` and `struct signal_info` (`SSI_LAYOUT`, `SIGNAL_INFO_LAYOUT`), and ceesafec checks its own side (its `_Static_assert`s). The mapping from signal source to record is the C's, arm for arm. |
| `kernel/io/timerobj.c` (236) | `kernel/io/timerobj.cee` | The type table and the six exports (`timer_obj_create`, `_create_disarmed`, `_settime`, `_gettime`, `_is_realtime`, `_from_kobject`). The expiry callback is `@context(irq)`: the five C functions it calls are imported `@effects()`, and its count and deadline arithmetic wraps as the C's unsigned arithmetic did, so it has no failing check. |

What stays C, and why:

- **The locks.** Each object takes its C spinlock around its own fields only, as the C did (as `pipe.cee` does), and
  nothing under the lock blocks, allocates or fails. The timer object's `op_lock` mutex still serialises settime's
  cancel and re-arm.
- **The killable waits.** These go through `wait_floor_until_killable`, which is `wait_event_killable(wq, cond(arg))`
  (`wait_floor.c`), since a wait entry is C state.

A read's wait loop is now `while (rc == 0)`, with `rc` the wait's result, rather than `for (;;)`. It runs the same
steps.

Supporting changes:

- `scripts/cee-gen.py` gets the two PORTS lines.
- `kernel/kernel.mk` adds `-I compat/linux` for the generated `signalfd.c`, which includes `linux_abi.h` by name, as
  the compat files do. The C used a relative path.
- `docs/kernel/io/design.md` gets a section, "Sources in CeeSafe".
- `compat/linux/lxfd.cee`'s and `kernel/io/eventfd.c`'s comments now name the `.cee` files.

## Proof

| Check | Result |
|---|---|
| `make cee-check` | PASS (241 generated files match their sources) |
| `python3 scripts/cee-share.py --gate origin/main` | `no tree has more C to convert than origin/main` (453 lines of C removed) |
| `make host-test` (Mac) | PASS |
| signalfd differential: `main`'s `signalfd.c` against the port, built side by side on the host (arm64, and x86-64 under Rosetta), through the type table each object carries, against stubs for the signal core, the per-CPU thread and the locks. 200000 cases: 0-11 pending signals, each with a random number (1-64), a random source (all five, and two values that are none of them, to reach the default arm) and random fields, half thread-directed and half shared; random masks; read lengths 0, 1, 127-129, 255, 256, 384, 1000 and 2048. | Each case compared the return value, every byte of a pre-filled 2100-byte buffer, the signals consumed and those left, the thread's undo sets, `ready` before and after, `read_undo`'s reinjection and wake, six `set_nonblock` answers, and `set_mask` on the signalfd and on an object of another type: 0 mismatches, 181861 records read. Against the port with `LX_SI_TKILL` -6 → -5: 22820 mismatches. |
| timer differential: `main`'s `timerobj.c` against the port, side by side the same way, against a stubbed clock, timer, mutex and wait queue that log every call. 200000 cases, each a random sequence of up to 30 operations on one object: creation armed (`initial_ns` 0 included) or disarmed; expiries fired from the stub, re-arming or not; settime re-arming and disarming, with either out-parameter null; gettime; non-blocking reads of lengths 0-16; `ready`; `set_nonblock` with 0, 1 and other values; `is_realtime`; `from_kobject` on the object, null and another object; clock steps to near 2^64; release. | The logs of every answer and every call into the timer, clock, locks and wait queue were identical: 0 mismatches over 13190500 entries. Against the port with an expiry adding 2: 25417 mismatches. A first mutant, the remaining-time test `>` → `>=`, gave 0: it is equivalent, since `deadline - now` is 0 when the two are equal. |
| `make test` (debug, x86-64, Mac) | PASS 191.7 s (`lxtest`'s signalfd and timerfd sections, init's timer self-test) |
| `make ARCH=aarch64 test` (debug, Mac) | PASS 200.6 s |

### Speed

Roadmap-2.0 rule 5 asks for each port to be within 5% of the C. The benchmark builds the same two pairs of objects
with clang -O2, against the same stubs, and takes the median of nine alternated runs of 2000000 (signalfd) or 5000000
(timer) iterations, in ns:

| Benchmark | arm64, C | arm64, CeeSafe | ratio | x86-64 (Rosetta), C | CeeSafe | ratio |
|---|---|---|---|---|---|---|
| a signalfd read of 8 records | 110.1 | 101.3 | 0.921x | 181.7 | 142.2 | 0.783x |
| a timer expiry (re-arming), then a read | 10.8 | 11.1 | 1.027x | 21.1 | 21.2 | 1.004x |

Both are within 5% on both architectures. The signalfd read came out faster than the C, which was not
investigated.

## Validation

The full matrix ran on both architectures at `2c8e9487`. It ran on the owner's laptop (i7-4700HQ, WSL Debian 13 with
the mini's and CI's toolchain: clang 19.1.7, QEMU 10.0.13, ceesafec 0.95.69), with four AArch64 debug steps run on
this Mac. Those four failed on the laptop for its speed alone (below). The run was stopped once, when the laptop moved
networks, and resumed: the steps that had passed were not rerun.

| Step | x86-64 | AArch64 |
|---|---|---|
| Builds: debug, release, chaos, harness-break | PASS | PASS |
| `make cee-check` | PASS | |
| `make host-test` | PASS (34 checks) | PASS (34 checks) |
| `make fuzz` | PASS | PASS |
| `make analyze` | clean (13 baselined, 0 unexpected) | clean (13 baselined, 0 unexpected) |
| Debug `make test`, `QEMU_SMP=1` (network harness included) | PASS 215.3 s | PASS 269.5 s |
| Debug `make test`, `QEMU_SMP=2` | PASS 226.3 s | PASS 281.2 s |
| Debug `make test`, `QEMU_SMP=4` | PASS 240.8 s | PASS 202.7 s (Mac) |
| `make test-smp2` | PASS 230.1 s | PASS 282.0 s |
| `make test-chaos` | PASS 240.5 s | PASS 185.5 s (Mac) |
| `make test-harness-retry` | PASS 242.0 s | PASS 217.9 s (Mac) |
| Release `make test` | PASS 19.8 s | PASS 31.4 s |
| `make test-security` | PASS 1025.2 s | PASS 915.1 s (Mac, second run) |
| Release `make test-install` | PASS 311.5 s | PASS 516.0 s |
| Release `make test-entropy` | PASS 19.9 s | PASS 31.7 s |
| Release `make test-net-login` | PASS 113.0 s | PASS 163.8 s |

The laptop's AArch64 runs of the four steps marked "Mac" failed on two self-tests. Neither involves signalfd or the
timer object:
- `process-user` failed its 15 s hang bound (19.4-22.6 s).
- `signal-async` returned status 52: the child's signal came before the parent's spin loop.

Main's `38fdfb4f`, this branch's base, failed the laptop's `QEMU_SMP=4` boot the same way (19,569 ms, status 52). On
that host, emulated AArch64 runs the self-tests in 241-256 s, against 146 s on the Mac.

The Mac's first `test-security` failed `signal-async` (status 52, 279 ms) in its unverified boot. In that boot
`process-user` took 14.4 s, against 9.5 s in the same run's signed boot. The Mac's load average was 13-14 from an
Android NDK build and Spotlight, neither of them this work's. The rerun passed, with `signal-async` at 57 and 55 ms.

`docs/testing/flakes.md` records the sightings under `signal-async`, and backlog TEST-33 the probe's missing timing
report. No bound was widened. Branch CI was not awaited, as the owner asked (2026-12-08).

## Limits

- Neither differential exercises a blocking wait. In the boots:
  - init's self-test blocks in a plain read of a periodic timer, so the timer object's wait runs through the port.
  - Every signalfd read in `lxtest` finds its signal already pending, and its timerfd waits are polls. No test makes
    a signalfd read block.
  - The port's signalfd wait is the C's: the same `wait_event_killable`, through `wait_floor_until_killable`, with
    the same predicate (the mask re-read under the lock, against `signal_pending_set`).
- The differentials stub the signal core and the timer wheel. Those are C, unchanged, and the boots drive them
  through the port.
