# CeeSafe port: cred, extable, modsig and ksym, 2026-12-07

The owner started a unit of porting the kernel's C to CeeSafe and chose
its first batch, the "pure-logic batch": `kernel/process/cred.c`,
`kernel/security/keyring.c`, `kernel/core/extable.c`,
`kernel/module/modsig.c` and `kernel/module/ksym.c`. Four are ported here;
`keyring.c` stays C (below, and backlog BOOT-11).

## Scope and baseline

Branch `cee-port-1` from main at `a5b82066` (#550's merge), with main's
pin, ceesafec 0.95.65; independent of the pin's move to 0.95.67 (#553),
whose generated kernel C differs from 0.95.65's only in comments and
hosted-only code. In scope: the four files, the declarations their
CeeSafe needs, and the documents that named them. Behaviour is unchanged:
every caller, export and error is the C's.

## What changed

| C (removed) | CeeSafe | Notes |
|---|---|---|
| `kernel/process/cred.c` (93 lines) | `kernel/process/cred.cee` | The credential rules as pure functions with exported wrappers; `cred_kernel` an exported const static; `struct credentials`' size and `CRED_NGROUPS_MAX` checked against `kernel/cred.h` (`@cvalue`); `cred_setgroups` checks the count before it makes a slice |
| `kernel/core/extable.c` (44) | `kernel/core/extable.cee` | The fault path's fixup lookup, `@context(irq)`; the entry size checked against `struct ex_entry` |
| `kernel/module/modsig.c` (66) | `kernel/module/modsig.cee` | The signature trailer: every refusal a `Verdict` with its reason and errno; the trailer's offsets checked with `__builtin_offsetof`; enforcement read through `MODSIG_ENFORCE()` |
| `kernel/module/ksym.c` (104) | `kernel/module/ksym.cee` | The export index's heap sort and binary search; the module ABI version imported from C (`COSMO_MODULE_ABI_VERSION`, 12) |

ceesafec 0.95.65 refuses an import whose C name is reserved (N0292, even
through `@cname`), so the linker scripts' `__ex_table_start`/`_end` and
`__ksymtab_start`/`_end` are now `kernel_ex_table_*` and
`kernel_ksymtab_*` (both architectures' `linker.ld`), declared in
`extable.h` and `ksym.h`; the memory and module documents name them.
CeeSafe 0.95.67 (CeeSafe ADR 0328, raised by this port) allows such
imports, but the new names are kept: they match the kernel's other
linker symbols and need no newer compiler. `modsig.h` gains
`CONFIG_MODULE_SIG_ENFORCE`'s default and `MODSIG_ENFORCE()`;
`tests/host/host.mk`'s `test_cred` links CeeSafe's runtime core and the
host's `ceesafe_panic`. `scripts/cee-gen.py` lists the four sources.

`keyring.c` stays C: the UEFI loader compiles it into its verified-boot
check (`boot/uefi/boot.mk`, `LOADER_KCRYPTO_OBJS`). The loader already
builds CeeSafe (#550), so the port is a build change there; recorded as
backlog BOOT-11 rather than widening this PR.

The documents that named the C files name the CeeSafe ones: the module
and security architecture notes, the module API's headings, the process
design note, the syscall and Linux API tables, and the module and
security READMEs.

## Proof

| Check | Result |
|---|---|
| `make cee-check` with 0.95.65 | PASS: `1 negative source(s) refused as their annotations say` |
| `python3 scripts/cee-share.py --gate origin/main` | `no tree has more C to convert than origin/main` (307 lines of C removed) |
| `make host-test` (`test_cred`, `test_module_symbols` among them) | PASS on both architectures |
| The self-tests that exercise the four: `uaccess`, `uaccess-guard` (the fixup table), `ksym`, `modsig`, `module-load`, `module-reject`, `module-fail`, the `module-zombie-*` tests and `module-cycle`, the `signal-*` and credential tests | ok in every debug boot below |
| x86-64 on a real Intel CPU (i7-4700HQ, Hyper-V generation 2, nested VT-x, `tools/hyperv-vmx-run.sh`) | 528 of 534 self-tests ok; the 6 that fail are the six known to fail under Hyper-V on main (DRV-20, DRV-21, BLK-12, NET-27, USR-14); the boot logs `ksym: 196 exported symbols (module ABI v12)` and `module: signatures enforced, 2 trusted key(s)` |

## Validation

The matrix at `42226aef` (the code; the commits after it change only
documents), ceesafec 0.95.65, 2026-12-07. x86-64 on the Linux host (the CI
image, Debian clang 19.1.7, QEMU 10.0.13, one container of 4 CPUs at CPU
weight 128, 0.95.65's Linux build from the release, `qemu-utils`
installed in the throwaway container). AArch64 on the Mac (Apple clang
21, QEMU 11.1.3): `scripts/matrix.sh` for the static steps, then its seven
boots in its order with its load wait; its `make analyze` on the Linux
host (backlog BUILD-13, in #553).

| Step | x86-64 | AArch64 |
|---|---|---|
| debug, release, chaos and harness-retry builds, `make cee-check` | PASS | PASS |
| `make host-test` | PASS (101 programs) | PASS (101 programs) |
| `make fuzz` | PASS | PASS |
| `make analyze` | clean (13 baselined, 0 unexpected, 0 stale) | clean (13 baselined, 0 unexpected, 0 stale), Debian clang 19.1.7 |
| debug `make test`, `QEMU_SMP=1` | PASS in 264.9 s | PASS in 177.0 s |
| debug `make test`, `QEMU_SMP=2` | PASS in 283.0 s | PASS in 170.7 s |
| debug `make test`, `QEMU_SMP=4` | PASS in 290.2 s | PASS in 178.4 s |
| `make test-smp2` | PASS in 283.1 s | PASS in 174.9 s |
| `make test-chaos` | PASS in 203.0 s (see below) | PASS in 198.6 s |
| `make test-harness-retry` | PASS in 203.1 s (see below) | PASS in 194.5 s |
| `make BUILD=release test` | PASS in 22.0 s | PASS in 21.0 s |

On the Linux host x86-64 `test-chaos` and `test-harness-retry` ended
`boot-test: FAIL after 305.5s` and `305.0s`, `timeout`, with all 534
self-tests ok, while two processes outside the container held a CPU each.
The same two boots on a CI-equivalent machine (Debian 13 under WSL,
clang 19.1.7, QEMU 10.0.13, i7-8700B, idle) passed with 160 s of
self-tests against 222 s, every test slower on the shared host, one-CPU
tests included; recorded in `docs/testing/flakes.md` with the earlier
sightings of that machine's 300 s timeouts. The network harness passed
in every debug boot; `test-harness-retry`'s recovery on its second
attempt is the outcome its broken first connection requires. QEMU on the
Mac ran at nice 0. No budget was changed and no assertion weakened.

## Limits

- The four files are ported as they were, without redesign; their
  callers are untouched.
- `keyring.c` is not ported (BOOT-11).
- The AArch64 analysis ran on the Linux host's compiler, not the Mac's
  (BUILD-13).
