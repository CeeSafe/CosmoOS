# CeeSafe port, user-facing ABI: the native signal ABI, 2026-12-08

This is the second porting unit's third PR. The unit's scope is the owner's, "User-facing ABI": the C that takes
structs or arguments from user space.

## Scope and baseline

Branch `cee-abi-3` from main at `38fdfb4f` (#560's merge). In scope: `kernel/process/native_signal.c`, the native
personality's signal ABI. It builds the frame a handler runs on, copies `struct cosmo_sigaction` in and out for
`sigaction`, handles `sigprocmask` and `sigpending`, and in `sigreturn` reads back a frame the program may have
written itself.

Behaviour is unchanged, with one exception, which no build can reach (below).

## What changed

| C (removed) | CeeSafe | Notes |
|---|---|---|
| `kernel/process/native_signal.c` (245 lines) | `kernel/process/native_signal.cee` | The frame is a word buffer laid out as the C's `struct native_sigframe`: magic, mask, the registers (`sizeof(struct arch_user_regs)` bytes, from the C compiler), `fpu_len` and its pad, the 640-byte image, the `struct cosmo_siginfo`. A handler's stack gets the same bytes. The records the calls take (`signal_info`, `sigaction_k`, `cosmo_sigaction`, `cosmo_siginfo`) are CeeSafe structs, and the C compiler checks every field's offset. The file has no architecture conditional, as before. |

The one difference: `sigreturn` restores the FP/SIMD image only if the frame's `fpu_len` equals the architecture's
image size *and* fits the frame's 640 bytes. The C checked only the first. For an image larger than 640 bytes, which
the frame call never saves (it warns), a program could write that size into `fpu_len`. The C would then hand the
restore a pointer whose image ran past the frame on the kernel stack. No architecture has such an image: x86-64's is
512 bytes and AArch64's 520, both constants. So the check changes nothing a build can do, and the port does not carry
the overread.

Supporting changes:

- `scripts/cee-gen.py` gets the PORTS line.
- `docs/kernel/process/design.md` names the `.cee` file, says how the frame is laid out, and states the bound.
- `docs/kernel/syscall/design.md` names it too. The same sentence named `compat/linux/signal.c`, which is now
  `compat/linux/sigcalls.cee`.
- So does the comment in `kernel/include/arch/user.h`. The one in `kernel/include/kernel/syscall.h` is left as it is:
  that file belongs to another session's open work.

## Proof

| Check | Result |
|---|---|
| `make cee-check` | PASS (240 generated files match their sources) |
| `python3 scripts/cee-share.py --gate origin/main` | `no tree has more C to convert than origin/main` (245 lines of C removed) |
| `make host-test` (Mac) | PASS |
| Differential: `main`'s `native_signal.c` against the port, built side by side on the host (arm64 with `ARCH_AARCH64`, and x86-64 under Rosetta with `ARCH_X86_64`), against stubs that log every call with its arguments and a hash of the bytes they are handed, and an 8 KiB user memory. 200000 cases per architecture, each one entry point (the frame call, `sigaction`, `sigprocmask`, `sigpending`, `sigreturn`, about 40000 each) from one random world. The world sets the registers and the action (restorer zero 1 time in 6), the signal record (every source, signals from -1 to 33 and one past 2^32), the FP/SIMD image's size (0, 8, 512, 528, 640, 641, 704) and whether saving it works, and where the frame goes (in user memory, straddling its end, at 8). It also sets user memory, with a `cosmo_sigaction` (handler, flag sets, reserved and restorer) or a frame (the magic 3 times in 4, `fpu_len` the image's size or another), plus which copy fails, `arch_sigframe_enter`'s answer, and the blocked and pending sets. | The log covers every stub call, the answer, the thread's `syscall_nr`, the registers the frame call leaves, and a hash of all user memory afterwards. arm64: 0 mismatches over 2644770 entries (seed 1) and 2652097 (seed 3). x86-64: 0 over 2644077. Each run also has about 2500 `sigreturn`s with an image larger than the frame's room, in which only the old restores, the one difference above; the harness requires that the logs differ by exactly that restore call. Mutants: with `SA_RESTART` dropped from the accepted flags, 2984 mismatches; with the image moved one word down the frame, 73131. |
| `make test` (debug, x86-64, Mac) | PASS 190.4 s (538 self-tests); after the review's change, 184.1 s |
| `make ARCH=aarch64 test` (debug, Mac) | PASS 193.3 s (531 self-tests); after the review's change, 188.1 s |

### Speed

Roadmap-2.0 rule 5 asks for each port to be within 5% of the C. The benchmark builds the same pairs of objects with
clang -O2, against the same stubs with their logging and hashing off. Each run takes the median of nine alternated
runs of 3000000 iterations of one delivery (the frame call), its `sigreturn` and a `sigprocmask(SIG_BLOCK)`, in ns:

| | C | CeeSafe | ratio |
|---|---|---|---|
| arm64, three runs | 98.8, 97.5, 99.9 | 98.8, 97.3, 102.4 | 1.000x, 0.998x, 1.025x |
| arm64, after the last change | 100.2, 99.3 | 100.1, 98.6 | 0.999x, 0.993x |
| x86-64 (Rosetta) | 138.8, 140.2, 138.3 | 130.0, 131.1, 129.9 | 0.936x, 0.935x, 0.940x |
| arm64, after the review's change (below) | 97.9, 98.0, 97.9 | 90.9, 90.9, 90.8 | 0.928x, 0.928x, 0.927x |
| x86-64, after the review's change | 142.2, 142.0, 141.6 | 131.2, 132.3, 130.8 | 0.922x, 0.932x, 0.924x |

The first port measured 1.14-1.15x on arm64, and 0.98-1.00x on x86-64. CeeSafe zero-fills a local array, where the
C left `sigreturn`'s 34-word register buffer and 960-byte frame uninitialised until a C call filled them. A build of
the generated C with the two fills deleted measured 0.98x, so the fills were all of the cost. The registers of the
call now go into the start of the frame buffer: only `arch_sigreturn_frame` reads them, before the frame is copied
over them. That leaves one fill, and the times above. No check was removed. The x86-64 port's lead was not
investigated.

### The review's change

Codex's review of #563 found that the first version broke the kernel's rule that `unsafe` stays at the boundary
(`docs/build/ceesafe.md`). `fillFrame` took the registers and the signal record as raw pointers and copied the
registers with unchecked reads, and an `arg()` helper read the call's arguments through a raw pointer. Now
`native_signal_frame` turns the registers into a slice of `sizeof(struct arch_user_regs) / 8` words and the record into
a borrow. `fillFrame` takes those, so its register copy is bounds-checked. Each system call borrows its arguments once
and indexes them with checks. `badFrame` keeps the thread pointer only to hand it back to the signal core, and
`sigreturn` sets `syscall_nr` through its own borrow. The differential gave 0 mismatches again on both architectures:
arm64 seeds 1 and 3, x86-64 seed 2, with the same counts of the one difference. The layout mutant, rebuilt from the
new generated C, gave 73131 mismatches. The times are the last two rows above.

## Validation

**The full matrix was not run.** The owner paused porting on 2026-12-08 for the VM4 work, then asked for this PR to
be merged. What ran:

- The checks and boots in the Proof table, on this Mac, at the commits named there.
- After the rebase onto #562's merge (`1fb96eb2`), with all three of the unit's ports together at `4acffc8c`:
  - the generated files matched (244), `make cee-check` passed, the gate passed and `make host-test` passed;
  - debug `make test` (four CPUs, the default) passed on x86-64 in 202.2 s and on AArch64 in 206.5 s. The Mac's load
    average was 12-16 from another job.

Not run: the release, chaos, harness-retry, `test-smp2`, security, install, entropy and login steps, and the one- and
two-CPU boots. Branch CI was not awaited.

## Limits

- The differential stubs the signal core, the architecture's frame code and user copies. Those are C, unchanged.
  The boots drive them through the port. Init's signal probes (`init --probe signal`, `signal-poke` and the rest)
  deliver to handlers and return through `sigreturn` on both architectures. The `signal` probe loads the vector
  registers, raises SIGUSR1 at a handler that overwrites them (`trample`), and checks they come back as they were: the
  FP/SIMD image's round trip seen from user space.
- The differential's frames come from the stubs, not from a handler. The probes are what run the frame call and
  `sigreturn` against each other on real hardware state.
