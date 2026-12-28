# The stack check is the build's, 2026-12-29

Branch `build/stack-check`, from main `4eea3c5d`. Closes the gap that `2026-12-28-unbounded-recursion-report.md` left: nothing
in the build ran `ceesafec stack`, so a new recursion was not refused. Backlog DRV-45.

## What it does

`build/rules.mk` runs `scripts/cee-gen.py --stack` over each CeeSafe source of the kernel and of its modules, with the flags
the object is compiled with, before it compiles the object. A recursion with no stated depth is an error, and so is a call
path inside the source past 16 KiB. How to answer one is in `docs/build/ceesafe.md`, "The kernel's stack".

- `ceesafec stack` alone only warns of a recursion under `--kernel cosmoos`. A `--limit` that is named, 16384 here, makes it
  an error. `--deny-warnings` does not in 0.95.134.
- It hangs on the object and not on `make cee`, because the flags decide the frames: they differ by architecture, by debug
  and release, and by file (`EXTRA_CFLAGS`).
- It is left out (`CEE_STACK=0`) for the test images that are the same sources with one setting changed, and for
  `make reproducible`. A source tarball has no ceesafec.

## What it found

PR #787 and the report of 2026-12-28 took every other recursion to be stated. Three sources had one that was not:

| | |
|---|---|
| `aml_hw.cee`, `memory` | an access that is not aligned calls it for each byte: 2 |
| `cosmofscrash.cee`, `walk` | the code stops at a depth of 5: 6 |
| `aml.cee`, 41 functions | **two ways without a limit** |

The first of `aml.cee`: a region in PCI settings needs its device's address, which is `_ADR`; that may be a field; and the
field may be in the device's own settings. `evaluate` counted methods inside methods (`RUNS`) and not fields. A table of 30
bytes was enough. The second: `unit` refused a field nested 4 deep, and `enter`, which sets a bank first, did not, so a chain
of bank registers nested once for each. Firmware is not trusted to be right, and the interpreter runs at boot.

Now a number that a PCI address needs and that a method or a field has to give may need one more address, and that one's
numbers have to be plain; and `enter` refuses as `unit` does. Both end in `E_LIMIT`, as the other limits do.

This refuses something that worked: an address given by code that reads PCI settings whose address is given by code too.
No table at hand has one.

## The exception

`aml.cee` states its depths and still counts as 109,512 bytes on x86-64 and 200,288 on AArch64, because the report takes all
41 functions' frames times the sum of the depths. `STACK_LIMITS` gives it 256 KiB. What it can take was computed from the
generated C's calls and the compiler's frame sizes, with each function only as deep as its own check lets it:

| | debug | release |
|---|---|---|
| x86-64 | 3,280 | 3,216 |
| AArch64 | 4,192 | 4,160 |

This was a script for the occasion, not a check: a later change to `aml.cee` is held to stating its depths, and not to these
numbers. Apple's clang moves cold code out of `go` in 239 pieces, which the report adds to its frame (2,112 for 200), so the
report's own numbers are lower with another compiler.

## Tests

- `make cee-check`: the check refuses `tests/ceesafe/stack/unbounded.cee` and accepts `stated.cee`.
- `blk.cee` and `tcp.cee` as they were before PR #790, put back: the build stops at each, and makes no object.
- `test_aml`, "aml nesting". `tools/aml-nesting-probe.py`: passes; `--old` is a stack overflow under the sanitizer.
- A tree as `make dist` makes it, assembled by hand, builds the x86-64 kernel and modules with a `ceesafec` that fails when it
  is run. (`make dist` itself needs GNU `mv`, and was not run on this Mac.)

## What it costs

A clean build of the kernel and the modules with `-j6` on an Apple M1, each once, on a machine that was busy with other work,
so only the size of the difference says something:

| | without | with |
|---|---|---|
| AArch64 debug | 23 s | 74 s |
| AArch64 release | 25 s | 93 s |
| x86-64 release | 46 s | 135 s |
| x86-64 debug | 136 s | 156 s |

A later build checks only what it compiles again.

## Validation

- The kernel and the modules build with the check on both architectures, debug and release.
- `make test QEMU_SMP=4` on an Apple M1 host, debug: passed for x86-64 and AArch64.
- Host tests that run the interpreter: `test_aml`, `test_acpi` and `test_tpm` passed on macOS.
  `test_acpi_devices`, which runs it over whole tables, does not build there and was not run.
- Not run here: the rest of the host tests, `fuzz`, `analyze` (its baseline is for CI's compiler, and `aml.c` changed),
  `test-smp1`, `test-smp2`, `test-chaos`, `test-harness-retry`, the release boots, and `cee-check` with a compiler other
  than Apple's clang.

## Gaps

- One source at a time: a recursion through two sources, or through C, is not seen, and neither is a path that is too deep
  only with its callers.
- The depths are stated, not checked: the comment above each is the argument for it.
- An object made with `CEE_STACK=0` is not checked by a later `make`.
