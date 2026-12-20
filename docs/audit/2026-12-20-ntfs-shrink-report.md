# USR-15: room beside Windows, `cosmo-shrink`, 2026-12-20

The second of the three changes the owner planned on 2026-12-20 for
installing beside Windows: shrinking Windows' NTFS partition from the live
system, so `cosmo-install --free` (#605) has a free stretch on a disk
Windows fills. Backlog USR-15. The third, a boot entry, is BOOT-12.

## Finding

`cosmo-install --free` needed free space already on the disk. On the
laptop that space was made by hand from Windows before the first install.

## What changed

| Change | Where |
|---|---|
| `cosmo-shrink --check PARTITION` and `--size SIZE PARTITION`: a whole user program in CeeSafe, the volume and the table planned before any write, then the volume, the table (backup first) and a `RESCAN` | `userland/system/cosmo-shrink.cee` |
| The volume: the last cluster in use from `$Bitmap`; the refusals (BitLocker, not NTFS 3, dirty, a journal not clean, a hibernated `hiberfil.sys`, bad clusters, attribute lists); the writes: `$Volume`'s dirty flag in `$MFT` and `$MFTMirr`, the boot sector's backup at the new end, `$Bitmap`'s padding bits and freed clusters, `$Bitmap`'s length, allocation and runs, `$BadClus`'s `$Bad`, the boot sector last | `userland/system/ntfs_shrink.cee` |
| The partition's end in both copies of the table, the CRCs again, the edit parsed to every partition as it was but that end | `userland/system/install_table.cee` (`install_shrink_plan`; the table's reading shared with `--free` as `loadTable`) |
| `--free`'s refusal for too little space names `cosmo-shrink --check` | the same |
| The checks: `test_ntfs_shrink` (host, mkntfs volumes of 512- and 4096-byte sectors), `test_install_table`'s shrink, test-install's `alongside` stage now starting from a disk with no free space | `tests/host/`, `tests/boot/install_test.py` |
| ntfs-3g in the toolchain image, for those checks | `ci/Dockerfile` |
| The design, the guide, testing.md | `docs/userland/design.md`, `docs/guide/installing.md`, `docs/userland/testing.md` |

The installer section's last paragraph, which #605 ran into the next
sentence, is two paragraphs again. No new C (`cee-share.py --gate`).

## Tests

On the mini:

| Run | Result |
|---|---|
| CeeSafe gate | no tree has more C to convert than `origin/main` |
| `test_ntfs_shrink`, `test_install_table`, and the rest of `make host-test` (x86-64) | PASS |
| x86-64 release `make test-install` | PASS: `alongside` (no free space; `--free` refused naming cosmo-shrink; vdc3 458 -> 300 MiB, its smallest 232; ntfsresize consistent, `/big.bin` intact; `--free` in the 158 MiB; boots alone into `ahci0p0p6`), and every other stage |
| AArch64 release `make test-install` | PASS: the same; boots alone into `vda6` |
| x86-64 debug `QEMU_SMP=2 make test` | `boot-test: PASS` (541 self-tests) |

### Windows' chkdsk on a volume Windows made

Not in CI. Windows on the mini made a 512 MiB fixed VHD, GPT, with one
400 MiB NTFS partition (after its reserved partition), formatted it, and
wrote 201 files (20 MiB of random bytes and 200 small ones) with their
SHA-256s. A host driver in WSL, linking the same `ntfs_shrink.c` and
`install_table.c` as `cosmo-shrink`, shrank the partition, then Windows
mounted the VHD again:

| Shrunk to | Sectors written | chkdsk (read-only) | chkdsk /f | then | Files |
|---|---|---|---|---|---|
| 200 MiB (`$Bitmap`'s allocation 4 clusters to 2) | 12 | no problems, 51199 allocation units | no problems | not dirty | 201 identical |
| 134 MiB, the smallest it says (133 refused) | 11 | no problems, 34303 allocation units | no problems | not dirty | 201 identical |

Before the check, `fsutil dirty query` said the volume was dirty, as
planned.

## Not done

- No data is moved, so a volume shrinks only past its last cluster in use.
  Windows' "Shrink Volume" moves files and goes further.
- A `$Bitmap` or `$BadClus` with an attribute list, records the MFT's
  first record does not map, and recorded bad clusters are refused, not
  handled.
- Booting the installed copy without the firmware's menu is BOOT-12.
