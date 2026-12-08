# CeeSafe port, user-facing ABI: /dev/console and /dev/tty, and System V shared memory, 2026-12-08

This is the second porting unit's second PR. The unit's scope is the owner's, "User-facing ABI": the C that takes
structs or arguments from user space.

## Scope and baseline

Branch `cee-abi-2` from main at `38fdfb4f` (#560's merge). In scope:

- `kernel/tty/ttydev.c`, the `/dev/console` and `/dev/tty` character nodes and the "which terminal is this handle"
  answers (`tty_of_vnode`, `tty_of_open`, `tty_name_of_open`) the native and Linux terminal calls share.
- `kernel/ipc/shm.c`, the System V shared-memory registry behind the Linux personality's `shmget`, `shmat`, `shmdt`
  and `shmctl`: keys, sizes, flags and modes from user space, and the segment lifecycle.

Behaviour is unchanged. No out-of-scope defect was found.

## What changed

| C (removed) | CeeSafe | Notes |
|---|---|---|
| `kernel/tty/ttydev.c` (232 lines) | `kernel/tty/ttydev.cee` | The two ops tables, `tty_of_vnode`, `tty_of_open`, `tty_name_of_open` and `tty_dev_init`, with the C's calls into `tty.c` and `pty.c` in the C's order and the C's reference rule: a terminal looked up for a call is put before the call returns, and the one an open pins in `f->priv` is put by its release. No lock. |
| `kernel/ipc/shm.c` (281) | `kernel/ipc/shm.cee` | The registry on the CeeSafe kernel library's `List`, with a `SPINLOCK_INIT` static lock, as `udp.cee`. The segment record `Seg` is the file's own, and C sees only `struct shm_segment *`. Nothing under the lock blocks, allocates or fails. The reference and attach counts and the next id wrap, as the C's unsigned counts did; the C's `g_next_id++` on an `int` was undefined past `INT_MAX`. The two `KASSERT`s are panics with the C's text. The list walks compare against the head, as `list_for_each_entry` does (below). |

Supporting changes:

- `scripts/cee-gen.py` gets the two PORTS lines. `shm.cee` builds with the kernel library.
- `kernel/kernel.mk` adds `-I compat/linux` for the generated `shm.c`, which includes `linux_abi.h` by name.
- The design docs name the `.cee` files: a section in `docs/kernel/ipc/design.md`, and lines in
  `docs/kernel/tty/architecture.md`, `docs/kernel/object/design.md`, `docs/kernel/security/design.md` and
  `docs/compat/linux/api.md`.
- So do the comments in `compat/linux/lxmem.cee` and `kernel/include/kernel/tty.h`.

## Proof

| Check | Result |
|---|---|
| `make cee-check` | PASS (241 generated files match their sources) |
| `python3 scripts/cee-share.py --gate origin/main` | `no tree has more C to convert than origin/main` (513 lines of C removed) |
| `make host-test` (Mac) | PASS |
| tty differential: `main`'s `ttydev.c` against the port, built side by side on the host (arm64, and x86-64 under Rosetta), each registering its ops tables through a stubbed `ramfs_mkchr`, against stubs for the terminal layer, the pty layer and the file calls. Init four times, with either or both `ramfs_mkchr` calls failing. 200000 cases, each with a random controlling terminal (none, the console, a pty slave, another), a terminal pinned by an earlier open (none or one of three), poll events (all 16 sets), `set_nonblock` values from -2 to 2, and the terminal layer's answers. Each case ran every op of both nodes, `tty_of_vnode` on both nodes and another, and `tty_of_open` and `tty_name_of_open` on each kind of handle (the console object, a file on either node or another, a pty's file, not a file) with buffer sizes 0-20. | Every call into the stubs with its arguments, and every answer and name byte, logged: 0 mismatches over 49911077 entries, and the four inits identical. Against the port with `/dev/tty`'s poll queue no longer matching the pinned terminal: 12491 mismatches. |
| shm differential: `main`'s `shm.c` against the port, side by side the same way, each with its own registry, against stubs for the backing file, the allocator and `cred_in_group` that log their calls. 50000 sequences of up to 60 operations: shmget over six keys (IPC_PRIVATE twice), eleven sizes (0, 1, 4095-4097, 100000, the user window and one past it, near 2^64) and random flags (IPC_CREAT, IPC_EXCL, every mode, high bits); lookups by known and unknown ids; attaches, fork duplicates, detaches and unrefs on the references held; IPC_STAT; IPC_RMID; access checks. Random credentials (euid, egid, the group answer, PRIV_SYS_ADMIN with and without uid 0), and the backing file, its truncate or the record's allocation each failing 1 time in 20. | Every answer, every stat field, and every stub call (modes, sizes, which vnode is put) logged: 0 mismatches over 4896841 entries. After each sequence the references were dropped and the segments removed, with no record or vnode left. Against the port with the group triad's shift 3 → 4: 41618 mismatches. |
| `make test` (debug, x86-64, Mac) | PASS 190.9 s |
| `make ARCH=aarch64 test` (debug, Mac) | PASS 177.5 s |

### Speed

Roadmap-2.0 rule 5 asks for each port to be within 5% of the C. The benchmark builds the same pairs of objects with
clang -O2, against the same stubs, and takes the median of nine alternated runs of 3000000 iterations, in ns:

| Benchmark | arm64, C | arm64, CeeSafe | ratio | x86-64 (Rosetta), C | CeeSafe | ratio |
|---|---|---|---|---|---|---|
| `/dev/tty`: read, ready, poll queue, then `tty_of_open` | 58.4 | 58.4 | 1.001x | 59.5 | 59.6 | 1.001x |
| shm: shmget of an existing key (8 segments), lookup, attach, detach | 13.2 | 13.2 | 1.001x | 20.6 | 20.8 | 1.013x |

The first shm port walked its list with the library's `List.first` and `List.next`, which return null at the end. It
measured 1.025x on arm64 and 1.09-1.17x on x86-64 over five runs, almost all of it in shmget (1.10x and 1.15x).

The access check compiled to the same instructions as the C's. The lookup loops differed by one compare and one
branch per node: `List.next` turns the head into null, and the loop then tests for null. The loops now compare
against the head, as `list_for_each_entry` does (`udp.cee`'s `linkAfter`). That is the same walk with no check
removed, and it measures as above.

## Validation

**Incomplete.** The owner paused porting on 2026-12-08 for the VM4 work, then asked for this PR to be merged as it
stood. These steps ran and passed. The laptop (WSL Debian 13 with CI's toolchain) ran at `7f7b7ed6`, the commit
before the rebase onto #561's merge. Its code is the same; the rebase added only #561's lines next to this PR's in
`scripts/cee-gen.py` and `kernel/kernel.mk`, and the history entry. The Mac ran at `3622cadd`.

| Step | x86-64 | AArch64 |
|---|---|---|
| Builds: debug, release, chaos, harness-break (laptop) | PASS | PASS |
| `make cee-check` (laptop) | PASS | |
| `make host-test` (laptop) | PASS (34 checks) | PASS (34 checks) |
| `make fuzz` (laptop) | PASS | PASS |
| `make analyze` (laptop) | clean (13 baselined, 0 unexpected) | clean (13 baselined, 0 unexpected) |
| Debug `make test`, `QEMU_SMP=1` | PASS 215.5 s (laptop) | not run |
| Debug `make test`, `QEMU_SMP=2` (laptop) | PASS 227.1 s | not run |
| Debug `make test`, `QEMU_SMP=4` (the default) | PASS 248.7 s (laptop; a firmware stall, retried by the harness) | PASS 197.8 s (Mac), and 177.5 s before the rebase |
| `make test-smp2` (laptop) | PASS 229.8 s | not run |
| `make test-chaos` | PASS 243.8 s (laptop) | PASS 213.5 s (Mac) |
| `make test-harness-retry` | PASS 239.4 s (laptop) | PASS 207.8 s (Mac) |
| Release `make test` (laptop) | PASS 20.0 s | not run |
| `make test-security` | stopped mid-run (laptop) | stopped mid-run (Mac) |
| Release `make test-install`, `make test-entropy`, `make test-net-login` | not run | not run |

The steps not run exercise neither file more than the boots above do: they are the AArch64 one- and two-CPU and
release boots, `test-security`, and the release install, entropy and login tests. Branch CI was not awaited.

## Limits

- The shm differential is one thread. It does not reach the keyed create's race path, in which another creator wins
  between the two locked sections; that path is the C's, line for line.
- The differentials stub the terminal layer, the VFS and the allocator. Those are C, unchanged, and the boots drive
  them through the ports: `lxtest`'s shm calls (41) and its open of `/dev/console`, and init's `/dev/tty` and
  `/dev/console` checks.
