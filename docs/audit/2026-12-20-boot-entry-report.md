# BOOT-12: the loader's boot entry, 2026-12-20

The last of the three changes the owner planned on 2026-12-20 for installing
beside Windows. After `cosmo-install --free` (#605) and `cosmo-shrink`
(#606), the installed copy still started only from the firmware's boot menu,
because the firmware's default is Windows' boot manager. Now the loader
writes the copy a UEFI boot entry. Backlog BOOT-12.

## Finding

Nothing wrote a `Boot####` variable or `BootOrder`. The kernel never calls
the firmware's runtime services after `ExitBootServices`, so `cosmo-install`
cannot write one, and the owner chose the loader to do it.

## What changed

| Change | Where |
|---|---|
| In boot services, the loader finds every CosmoOS ESP on a fixed disk: a GPT partition not behind USB or SD, holding the loader's own file and `\cosmo\kernel.elf`. One that no `Boot####` names (that partition and that file) gets an active entry, `CosmoOS`, first in `BootOrder`. An entry it finds stays where it is. Each outcome and failure is one `boot entry:` line, and the boot goes on. | `boot/uefi/boot_entry.cee` |
| Device paths, load options and `BootOrder` as bytes, with no firmware calls | `boot/uefi/load_option.cee` |
| The boot partition's GUID (`find_boot_partuuid`), moved into CeeSafe as `boot_partition_guid`; the loader calls both | `boot/uefi/main.c`, `loader.h` |
| `EFI_RUNTIME_SERVICES_HEAD` reaches `SetVariable`; `LocateHandleBuffer` takes its search type as the 32-bit value it is; the unused device-path constants are gone | `boot/uefi/efi.h` |
| `QEMU_VARS`: a writable firmware variable store | `scripts/qemu-run.sh`, `docs/development.md` |
| `test_load_option`, and test-install's `alongside` stage with a variable store | `tests/host/`, `tests/boot/install_test.py` |
| The design, the guide, testing | `docs/boot/`, `docs/guide/installing.md`, `docs/userland/` |

`boot/uefi/` has 33 fewer lines of C to convert and 788 more of CeeSafe
(`cee-share.py`). The CeeSafe copies with loops rather than `copyFrom`,
because `copyFrom` lowers to `memmove`, which the loader does not have.

## Tests

On the mini:

| Run | Result |
|---|---|
| CeeSafe gate | no tree has more C to convert than `origin/main` |
| `test_load_option` and the rest of `make host-test` (x86-64) | PASS |
| x86-64 release `make test-install` | PASS: `alongside`'s live system gives the new ESP `Boot0012` and the disk alone starts from it into `ahci0p0p6`; every other stage |
| AArch64 release `make test-install` | PASS: `Boot000D`, into `vda6` |
| x86-64 release `make test-images` | PASS (qcow2, vmdk, the ISO's install and boot) |
| x86-64 debug `QEMU_SMP=2 make test` | `boot-test: PASS` (541 self-tests) |

Under QEMU with a variable store, the release image booted three times
(x86-64) and twice (AArch64):

- **First boot:** `boot entry: Boot000B added: CosmoOS on partition ..., first in BootOrder`.
- **Every later boot:** `started from Boot000B` and `CosmoOS on partition ... is Boot000B, which started this boot`.

AAVMF formats an all-zero 64 MiB store on first use.

The first run found a bug. The matcher compared the GUID against the
start of the hard-drive node instead of its signature at byte 24, so
every boot added another entry.

## Not done

- The laptop's firmware (and Hyper-V's) has not run it yet. It is what
  the next stick written from `main` will show.
- A copy on USB is never registered, by design (the stick).
- `cosmo-install` does not say to start the stick again; the guide does.
  `cosmo-install` is C, and a line in it would add C to convert.
