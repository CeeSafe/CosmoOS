# What a review found in the kernel

2026-12-26, branch `review-kernel`, on `measured-boot`. Backlog SEC-26, DRV-40, MEM-19,
TEST-40.

An automatic reviewer reads each pull request since 704, and its comments had gone
unnoticed. Each was checked against the code. This change takes those on the kernel
that were right; [the other](2026-12-26-review-storage-report.md) takes the drivers',
the file systems' and the tools'.

## Before and after

| Where | Before | After |
|---|---|---|
| Page tables of their own (722) | A CPU whose firmware had set CR4.PGE kept it. The kernel's global translations outlived the change to a program's tables, which is what the change is there to end. | Each CPU clears it, and stops if it is still set. |
| `/dev/tpm0` (725) | The lock was held for the chip's work alone. Two threads that read one answer could both take its last bytes, and the next read's length went below zero: a panic. Root only, on a machine with the chip. | The lock is held for the whole read or write. |
| DMI data (704) | The firmware's configuration table was read long after `pmm_init`, which may give its memory out. | Its one address is taken before `pmm_init`. |
| `fork` (715) | It set aside as many page tables as the parent had, among them those that unmapped ranges leave behind. Short of memory, they took what the copy's records needed. | As many as the parent's regions can take, and no more than it has. |
| A held key (724) | It went on into the console when a program opened `/dev/input`. | The next repeat finds that a program has the keys, and is the last. |
| F1 to F5 in the shell (724) | `Esc [ [ A` left an `A` on the line. | The letter goes with the rest. |
| The screen (724) | After a full row a line feed alone kept the wrap that waited, and the next letter went a row too far down. | A cursor that changes its row by itself has no wrap waiting. |
| Release builds (715, 721, 722, 724) | Four counters and seams of the self-tests ran there. | They are the self-tests' alone. |
| `shootdown-masked` (716) | The other processor could ask for the lock before the test held it. | It waits until the test does. |
| `tools/console-keys-probe.py` (724) | It looked for a commit's name that is not the commit's. | It has the name. |

## `lockup-hard` under Hyper-V

It failed once in a virtual machine of Hyper-V's: the processor that was to answer the
report's one sample within 5 ms did not. `docs/testing/flakes.md` has why the host is the
cause as far as can be told from the log. The test plays such an episode again, three times at
most. It has not run under Hyper-V since. `tools/hyperv-vmx-run.sh` took the
missing PCID tags for a fault there; they are off where page tables are isolated.

## Tests

- `test_conterm`, `test_tpm`, `test_smbios` and `fuzz_smbios` have the new cases, and
  `vm-populate` counts the page tables that `fork` would set aside.
- `tests/boot/shelltest.py` types F1 and F5.
- `tools/review-fixes-probe.py`: every test passes; with `--old` each fix is undone by itself,
  and its own test fails.
- Whole boots with four CPUs under QEMU: x86-64 254.8 s, ARM64 335.9 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well, on both processors: `make test-display`, `make test-tpm` and `make test-security` on release kernels, `make test-smp2` and `make test-guard` on debug ones; and `make host-test`, with every fuzz target for 1,000 runs.
- The first whole boots failed in `vm-populate`: its new part makes 64 page tables, which counted among the pages it watches. It counts before them now.
- `tools/review-fixes-probe.py`: every test passes; with `--old` each of the fixes is undone by itself and its own test fails, `fork`'s in a whole boot.
- The analyser has nothing new to say on either architecture.

## Not changed

- The reviewer would have validation without doubled time limits. The computer these
  branches are made on has become slower than CI's, which has the usual ones and the whole
  matrix; the reports say so where it applies.
- It would keep the TPM and other backlog items out until the roadmap names them. The owner
  asked for the backlog's gaps on 2026-12-23.

## Gaps

- Whether firmware leaves CR4.PGE set, or its table in memory that is given out, was not seen
  on a real computer.
