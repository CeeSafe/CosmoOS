# Installing beside another system: `cosmo-install --free`, 2026-12-20

The owner's request: install CosmoOS on a disk that keeps Windows, making
the room during the installation, not by preparing the disk beforehand
(the laptop's free space was made by hand for the first install). This is
the first of three changes agreed on 2026-12-20: install into free space
(this one), shrink an NTFS partition to make the space (backlog USR-15),
and a loader that registers the installed copy's boot entry (BOOT-12).

## Finding

`cosmo-install DISK` took a whole disk: it refused a disk with a partition
table unless given `--force`, which replaced the table. `--list` printed no
partition types and no free space, so even a disk with room on it was
not usable without wiping it.

## What changed

| Change | Where |
|---|---|
| `--free [--size SIZE] DISK`: the ESP and the root added to the disk's GPT in its largest 1 MiB-aligned free stretch, or SIZE of it | `userland/system/install_table.cee` (`install_free_plan`), `cosmo-install.c` (`check_target`, `prepare_target`, `place_target`) |
| The table edited in place: the two first unused entries filled (named `EFI system partition`, `CosmoOS root`), both copies' CRCs recomputed, every other byte kept; the result parsed from memory and required to give the old partitions exactly and the two new ones | `install_table.cee` (`entryInto`, `reseal`, `editedRead`) |
| Written backup entries, backup header, primary entries, primary header; a failure afterwards writes the original table back | `install_table.cee` (`install_free_write`), `cosmo-install.c` (`fail`) |
| Refused: a disk the kernel cannot rescan (anything on it open, a VM's disk), no free stretch large enough (the stretch's size is printed), `--size` below the ESP and a 32 MiB root; usage errors for `--size` without `--free` and `--free` with `--mirror`, `--force` or `--list` | the same |
| `--list`: each partition's type (`type=esp`, `ms-basic-data`, `ms-recovery`, ...), then each disk's free stretches indented | `install_table.cee` (`install_list_print`) |
| The whole-disk table (`gpt_build` and its parse from memory), the table probe and the file copy moved from C, so the installer has fewer C lines than before | `install_table.cee` (`install_whole_build`, `install_has_table`), `install_copy.cee` |
| The design, the guide and the tests | `docs/userland/design.md`, `docs/guide/installing.md`, `docs/userland/testing.md` |

## Tests

On the mini, with the code at `4858e371` (the commits since change only the guide's example block and the docs):

| Run | Result |
|---|---|
| CeeSafe gate | no tree has more C to convert than `origin/main` |
| `test_install_table` (host; Windows-like disks of 512- and 4096-byte sectors) | PASS |
| x86-64 release `make test-install` | PASS: install, alongside (esp 409600-540671, root 540672-1005567; boots alone into `ahci0p0p6`), reboot, persist, grow, grow-again, fallback |
| AArch64 release `make test-install` | PASS: the same stages; the alongside disk boots into `vda6` |
| x86-64 debug `QEMU_SMP=2 make test` | `boot-test: PASS` (541 self-tests, the user-mode suite) |
| x86-64 debug `make test-install` | install and alongside PASS (the alongside disk boots alone); reboot fails on the AHCI rebind below, which predates this change |

`test_install_table` checks the plan (the ESP as entry 5 at 150 MiB, the
root as entry 6 to the stretch's end), the old entries byte for byte in
both copies, the new names, no sector outside the table changed, the
restore giving the original disk byte for byte, `--size`, each refusal's
text, a disk without a table, and the size parser.

## Not done

- No partition is shrunk to make room (backlog USR-15, the next change).
- The installed copy boots only when the firmware starts its loader; on a
  disk whose other ESP holds Windows' boot manager, that is the firmware's
  boot menu until a boot entry is written (BOOT-12).
- `--free` with `--mirror` is refused: two disks' free stretches would have
  to be sized together.
- On a debug build the kernel's AHCI selftests (`ahci-stop-ack`,
  `ahci-probe-rollback`, 2026-10-09) unbind and rebind the controller
  that holds an installed SATA disk. Its disk names change (`ahci0p0p2`,
  then `ahci4p0p2`), and test-install's `reboot` stage, which compares
  the kernel's `root=` line with init's, fails on such a build. CI runs
  test-install on release builds, which run no selftests at boot.
