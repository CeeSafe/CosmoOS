# A driver for the TPM 2.0

2026-12-24, branch `tpm`. A step of backlog BOOT-3 and BOOT-9, which stay open.

## Before and after

| | Before | After |
|---|---|---|
| A computer's security chip | no driver: nothing could be asked of it | `/dev/tpm0`, as on Linux |
| At boot | nothing said | `tpm: a TPM 2.0 by IBM, command buffers` |

## How it is done

[The design, "The TPM 2.0"](../drivers/acpi/design.md): `drivers/acpi/tpm.cee`, in CeeSafe.
Both ways to a chip that a PC has, the FIFO and the command buffers; on ARM64 the FIFO,
where the firmware's DSDT says it is. One program has the chip at a time, and it takes
`PRIV_SYS_ADMIN`.

`swtpm` is added to CI's image, for `make test-tpm`. Nothing else needs it.

## Validation

- `test_tpm`: a simulated chip of each kind, with counts from 1 to 64 bytes, registers
  slow to follow, commands of every length to 200 and more to 4096, and a stop at each
  step; 20,000 damaged DSDTs. Fifteen deliberate faults are each caught.
- `make test-tpm`: `lxtpm` against swtpm, a whole TPM 2.0, by `tpm-crb` and `tpm-tis` on
  x86-64 and by `tpm-tis-device` on ARM64; the chip's sums are `hashlib`'s.

- Whole boots with four CPUs under QEMU: x86-64 269.1 s, ARM64 336.7 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well, on release kernels and both processors: `make test-tpm`; and `make host-test`, with every fuzz target for 1,000 runs.
- The analyser has nothing new to say on either architecture.

## Gaps

- No real chip has been tried. Those in ARM64 servers are mostly reached through the
  secure monitor, which this driver does not do.
- No resource manager (`/dev/tpmrm0`), no event log, no `/sys/class/tpm`.
