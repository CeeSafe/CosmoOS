# CDs, DVDs and images of them

2026-12-24, branch `iso-files`.

## Before and after

| | Before | After |
|---|---|---|
| A CD, a DVD of data, or an ISO image on a stick | not read | `mount /dev/sda /mnt` |
| A CD or DVD drive on USB | refused with a line | a read-only disk, when a disc is in it |

## How it is done

[The design](../kernel-services/filesystem/iso/design.md). The reader was written from
the published standards, and `usb_storage.c` takes two more kinds of device.

## Defects that the tests found in it

- A file whose first piece was not whole blocks, with another after it, was read past
  the end of its page. `fuzz_ext` found it within a minute; such a file is now refused,
  and one is on the disc made by hand.
- A field that the device failed to read was taken for one that was not there, so that a
  file got its plain name instead of its own.
- genisoimage gives the directory that it moves others to an entry whose mode is
  nothing; the volume was refused for it.

## Validation

`test_iso`: five large volumes and one made by hand read back whole; each read and each
allocation failing in turn; small volumes damaged at random. `fuzz_ext`: 500,000
mutations of eight volumes, four of them discs.

- Whole boots with four CPUs under QEMU: x86-64 276.8 s, ARM64 376.3 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`, `make fuzz FUZZ_RUNS=50000`, the guide's pages against the release image on x86-64.
- The analyser has nothing new to say on either architecture.

## Gaps

- It has read what xorriso 1.5 and genisoimage 1.1 made, and no pressed disc. No real
  drive has been tried.
- Backlog VFS-15 (an image in a file cannot be mounted), DRV-35 (SATA drives, discs that
  are changed), VFS-14 (UDF).
- A disc of several sessions shows its first.
