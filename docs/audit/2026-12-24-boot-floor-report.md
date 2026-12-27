# Older systems, refused

2026-12-24, branch `boot-floor`. Backlog BOOT-5 closed.

## Before and after

| | Before | After |
|---|---|---|
| An older release, properly signed | starts for good | not below the security version of a release that has run here |
| A module of an older release | loads if its ABI number is the same | not with another security version |
| A new release that does not start well | `--rollback` | `--rollback`, as before |

## How it is done

[The design, "Older systems"](../boot/design.md). The number is in the kernel's file and not in
the manifest, whose layout every released `cosmo-upgrade` and loader checks to the byte: an
older system upgrades to this one without knowing of it. It starts at 0, so nothing
changes until a release raises it. When to raise it is the owner's: for a hole that lets
unsigned code in, or a signed system be started with it.

## Validation

- `make test-floor`, six starts of one machine: pass on both processors. In between the store
  gets a `CosmoFloor` of 9 such as a running system can make: it neither refuses anything nor
  keeps the floor from going up.
- `test_floor` on the host: every state of the variable, with every version, and a firmware that fails.
- `test_kernel_elf`, `test_upgrade_parts` on the host.

- Whole boots with four CPUs under QEMU: x86-64 241.1 s, ARM64 320.3 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well, on release kernels and both processors: `make test-floor`, `make test-tpm-unlock`, `make test-upgrade` and `make test-net-login`; and `make host-test`, with every fuzz target for 1,000 runs. `test-be`, the last part of `test-upgrade`, ran out of time once on x86-64 with other work on the same host, and passed when it ran alone.
- The analyser has nothing new to say on either architecture.

## Gaps

- The loader itself has no number: an older signed one is revoked in the firmware's `dbx`.
- A machine whose firmware settings are restored starts from a floor of 0.
