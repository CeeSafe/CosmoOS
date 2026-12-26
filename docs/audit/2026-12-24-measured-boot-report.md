# Measured boot

2026-12-24, branch `measured-boot`. Backlog BOOT-3 closed; BOOT-9 can use it.

## Before and after

| | Before | After |
|---|---|---|
| What was started, in the TPM | the firmware's part: registers 0 to 7 | the command line in register 8; the manifest, the kernel and the archive in 9 |
| Reading it | a program for Linux's `/dev/tpm0` | `cat /sys/class/tpm/tpm0/pcr-sha256/9` too |
| What it ought to be | | `scripts/mkmanifest.py registers IMAGE` |

## How it is done

[The design, "Measured boot"](../boot/design.md). The loader's reading of its files is in
CeeSafe now (`boot/uefi/boot_file.cee`; 60 lines of C are gone), and measures what it
read before it gives it to anyone. `/sys/class/tpm` is in `sysfs.cee`, over `tpm.cee`.

## Validation

- `make test-tpm`, by each device QEMU has, on x86-64 and ARM64: registers 8 and 9 are
  what the image's files make, and register 16 in `/sys` is what the chip said to
  `lxtpm`. With no chip, the loader and the kernel say nothing.
- `test_sysfs`'s `tpm`; `test_tpm`'s `registers`.

- Whole boots with four CPUs under QEMU: x86-64 275.4 s, ARM64 367.8 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well, on release kernels and both processors: `make test-tpm`; the changed pages of the guide; and `make host-test`, with every fuzz target for 1,000 runs.
- The analyser has nothing new to say on either architecture.

## Gaps

- Debian's plain ARM64 firmware since edk2 2025.02 does not know the chip, so nothing is
  measured there and the loader says nothing. The test starts the one built for Secure
  Boot, which does.
- The firmware's event log is not handed to programs, so what registers 0 to 7 hold can
  be compared but not explained.
- No real machine has been tried.
