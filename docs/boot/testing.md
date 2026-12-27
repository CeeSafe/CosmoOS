# Boot: testing

The boot subsystem is tested end to end under QEMU, at link time by the
build, and at run time by the kernel's own checks. There is no unit-test
harness for the loader yet; the items under "Not yet tested" are the
plan.

## End-to-end boot test

```sh
make test                  # debug image
make BUILD=release test    # release image
```

`tests/boot/run_boot_test.py` proves the loader path by requiring these
serial-log markers, in a run that ends with QEMU exit value `0x10`:

| Marker | Proves |
|---|---|
| `^cosmoboot-uefi v\d+` | firmware found and started `BOOTX64.EFI`; console works |
| `^jumping to kernel entry` | file read, ELF accepted, page tables built, ExitBootServices succeeded, memory map translated |
| `^CosmoOS kernel ` | the jump landed at `_start`, the higher-half mapping is right, the stack is usable |
| `^Boot: UEFI` | `bootinfo_init()` accepted the structure (it panics otherwise) and `loader_name`/`version` arrived intact |
| `^\[ INFO\] boot complete` | the kernel ran to its end on the loader-provided state |

The loader also prints, between the first two markers, the kernel's
virtual and physical placement, the page-table pool usage, `NX on|unsupported`,
and the full translated memory map. These are not asserted but are in
`out/<arch>-<build>/boot-test.log` for inspection.

On AArch64 the markers after `ExitBootServices` (`jumping to kernel
entry` onwards) reach the harness only through the serial port the
firmware's SPCR names (QEMU virt's PL011, recorded by `acpi_scan`;
design.md, "The serial console"), so every AArch64 boot also checks that
the record is right. The log holds the loader's `acpi:` lines: the OEM
and table list and the `SPCR:` verdict before `ExitBootServices`, the
MADT, MCFG, GTDT and FADT summary after it.

## Firmware discovery: `make test-platforms` (AArch64)

```sh
make ARCH=aarch64 test-platforms
```

`tests/boot/platform_test.py` boots the image under six QEMU
configurations (`gicv2`, `gicv3`, `lowmem`, `rndr`, `nornd`, `noserial`)
and requires each to reach the userland and print the kernel's platform
line. On the boot side it checks that the serial console came from the
SPCR (`console PL011 at 0x9000000 (SPCR, IRQ 33)` in every serial
variant), and in `noserial` (`QEMU_SERIAL=none`, the command line
`root=boot-disk serial=none` written into the image copy, which is then
re-signed with the build's key, `--key`) that a boot with no serial
console still reaches the userland, read through the virtio console.
Details are in `docs/kernel/arch/aarch64/testing.md`. A no-op on x86-64.

## In-kernel self-test `bootinfo` (`kernel/core/selftest.c`)

Runs in debug builds after the banner and checks properties
`bootinfo_init()` does not: the map has at least one entry; usable memory
is non-zero; `kernel_size` is non-zero; `kernel_virt_base` equals the
linker's `__kernel_start`; no two map entries overlap (O(n²) over the
merged map); and the entry containing `kernel_phys_base` is not typed
`USABLE` (it is `KERNEL`, or `LOADER_RECLAIMABLE` on firmware that
rejected loader types). A failure prints `SELFTEST: bootinfo ... FAIL:
<check>` and the harness fails the run.

## The kernel's file and its address

`test_kernel_elf` (`make host-test`) runs `elf.cee` on a small kernel file:
the image lands byte for byte, 60,000 random numbers put it on every part of
the window with the slide added to the listed addresses and to nothing else,
and each rule refuses with its own line. `fuzz_kernel_elf` (`make fuzz`) gives
it any file. `make test-security`'s `kaslr` stage boots three times and
requires three addresses, each also read in the kernel's log as root, then
once more with `kaslr=off`.

Every other boot test runs the kernel at a random address too, and
`make test-crash` requires a panic there to name its functions.

## Panic-path test through the boot mappings

```sh
make test-crash
```

The `CRASH_TEST=1` kernel writes to `0xFFFF900000000000`, an address in
neither the HHDM (`0xFFFF8000...`, `hhdm_size`: the guest's RAM rounded
up to a GiB) nor the kernel PML4 slot. The
expected `#PF` with `CR2=ffff900000000000 (not-present write kernel)`
confirms that the bootstrap tables map exactly what `design.md` says and
nothing more, and that NX/WP did not interfere with the report. See
`docs/build/testing.md` for the full marker list.

## Link-time check

`scripts/check-kernel-elf.sh` (run by the kernel link rule) verifies the
three PT_LOAD segments are W^X and that PT_NOTE exists, which is exactly
what `elf_load()` will check again at boot. `scripts/kernel-slide.py`, run
before it, lists the addresses in the image and proves the list against a
second link. A regression is caught
without a QEMU run.

## Manual inspection

```sh
llvm-objdump -p out/x86_64-debug/kernel/kernel.elf      # segments and PT_NOTE
llvm-readelf -n out/x86_64-debug/kernel/kernel.elf      # COSMO note, build-id
make run                                                # watch the loader on the terminal
make run QEMU_EXTRA="-d int,cpu_reset -D out/qemu.log"  # trace faults before the IDT is up
```

A triple fault during the handoff shows in QEMU's `-d int` log as a
`#PF`/`#GP` followed by `#DF` and a reset; `-no-reboot` (set by
`qemu-run.sh`) makes QEMU exit instead of looping.

## Failure modes and what they mean

| Output | Meaning |
|---|---|
| firmware shell prompt, no `cosmoboot` banner | image lacks `/EFI/BOOT/BOOTX64.EFI`, or the firmware did not enumerate the disk |
| `cannot locate own loaded image` | LoadedImage protocol missing: not a UEFI environment the loader understands |
| `cannot read \cosmo\kernel.elf from the boot volume` | file missing from the image, or the boot volume has no SimpleFileSystem (booting from a medium the firmware has no FAT driver for) |
| `kernel ELF rejected` preceded by a `cosmoboot: ...` reason | malformed, wrong architecture, W+X segment, overlapping segments, entry outside segments, missing or mismatched protocol note |
| `cannot allocate page-table pool` / `bootinfo` / `handoff stack` / `memory map buffer` | firmware could not find pages below 4 GiB: less than a few MiB of low RAM, or a firmware that rejects `AllocateMaxAddress` |
| `page-table pool exhausted` | `paging_pool_size()` under-estimated: a loader bug, usually after changing the identity-map size or kernel layout |
| `the direct map cannot cover what the kernel needs at entry`, after `<what> ends at 0x..., beyond the 0x... this CPU's page tables can map` | RAM, a table, the framebuffer or the console lies past the CPU's physical-address reach or 64 TiB (design.md, "The direct map") |
| `GetMemoryMap size query failed` / `GetMemoryMap failed` | firmware fault; not recoverable |
| `ExitBootServices failed` | the map changed during both attempts; extremely rare, indicates firmware activity during boot |
| `memory map does not fit in bootinfo` | more than ~630 merged entries; raise `BOOTINFO_PAGES` |
| `warning: firmware rejected loader memory types` | not a failure; the map shows kernel/bootinfo/page tables as `loader`, and the explicit fields in `cosmoboot_info` are authoritative |
| `jumping to kernel entry` then silence | the jump faulted before the kernel's IDT was loaded: wrong CR3, NX without NXE, or an unmapped entry address; use `-d int,cpu_reset` |
| `bootinfo: ...` panic | the kernel rejected the structure; the message names the field |

## AArch64 exception level 2

`scripts/qemu-run.sh` passes `virtualization=on` unless `QEMU_EL2=0`, so
The firmware matters as much as the CPU model: EDK2 hands EL2 over in
VHE host mode on a core that has FEAT_VHE, and the loader has to reach
EL1's registers through their `_EL12` aliases there
(`docs/kernel/arch/aarch64/design.md`, "The handover when firmware
keeps VHE"). The combination is covered by the guard boot under CI's
Debian AAVMF; locally both firmwares and both cores were run
(`make test-guard` with `OVMF_CODE` pointing at each).

The default AArch64 run has firmware hand over at EL2 and the loader
keep it (`docs/kernel/arch/aarch64/design.md`, "Exception level 2").
Two markers are required in that configuration —
`cosmoboot: EL2 stub at 0x… (N bytes)` from the loader and
`el2: stub v1 at 0x…; EL2 available` from the kernel — so a change that
silently loses EL2 fails the boot test instead of passing quietly. The
`el2` self-test then asks the stub for its version, hands it a different
vector table and takes it back, and checks an unknown selector is
refused (and, when a backend took EL2 and was then disabled by the boot
self-check, the stub must answer again: `arch_hv_disable` hands it
back through the switch's `HV_EL2_CALL_HANDBACK`, which the
`hv-disabled` self-test exercises with an injected self-check failure); `QEMU_EL2=0` exercises the other path, where the same test
asserts that there is no stub and that `el2_set_vectors` refuses. Both
configurations run four CPUs, which is what proves the secondary
trampoline's own drop from EL2 works: PSCI starts every AP at EL2 too.

## Verified boot: `make test-security`

Roadmap M5's acceptance (`tests/boot/security_test.py`, its own CI job,
`BUILD=release`, both architectures). Stage `verify`:

| Boot | Expected |
|---|---|
| `signed` | the loader's four `verified boot:` lines, the banner `Verified boot, key <id>`, `[ INFO] boot: verified boot, key <id>`, `sysctl kernel.verified_boot` = `yes <id>` |
| `kernel.elf` | one byte of the kernel's `.strtab` (no PT_LOAD covers it) changed: `verified boot: rejected \cosmo\kernel.elf: its SHA-512 does not match the signed manifest`, the FATAL line, and no kernel output for 8 s after |
| `boot.tar` | the archive's last byte changed: refused the same way, naming `boot.tar` |
| `cmdline` | the command line's final newline changed: refused, naming `cmdline` |
| `other-key` | the manifest signed again with a throwaway key: `is signed by key <id>, which this loader does not trust` |
| `forged-id` | that manifest with the trusted key's id written into its trailer: `the signature does not verify` |
| `no-manifest` | the manifest deleted: `cannot read \cosmo\manifest` |
| `unverified` | `$(OUT)/boot/noverify/` loader on the tampered-kernel image: boots, `UNVERIFIED BOOT` in the banner and a WARN in the log, sysctl `no` |

Stage `secureboot` boots under firmware built with Secure Boot (Debian's `ovmf`
and `qemu-efi-aarch64`), whose variable store is written with the image's own
certificate in it and nothing else (`tests/boot/efivars.py`):

| Boot | Expected |
|---|---|
| `secure-on` | `Secure Boot: on, this loader's signature was checked`, the kernel's line, `kernel.secure_boot = on`, and verified boot as ever |
| `secure-setup` | the same firmware with no key in it: `setup` |
| `secure-changed` | one byte of the loader's code changed: the firmware refuses it, and no line of ours appears |
| `secure-unsigned` | the signature taken off: refused |
| `secure-other-key` | signed with a key made for the test: refused |

`test_upgrade_parts` (host) has the upgrader's comparison of two signatures, with
every byte of one changed and the file cut at every length.

Stage `aslr` (user-space ASLR and W^X) is described in
`docs/kernel/process/testing.md`, "make test-security, stage aslr".

The files are changed through mtools at the ESP's offset
(`scripts/mkmanifest.py`'s `esp_get`/`esp_put`). Every ordinary boot
test also requires the `verified boot` lines and forbids `UNVERIFIED
BOOT` (`run_boot_test.py`), so CI boots only verified images.

## Older systems: `make test-floor`

`tests/boot/floor_test.py`, with one variable store for all its boots: the image installs itself;
the disk's kernel gets security version 2 in its note, and its manifest a new signature; its
first boot refuses nothing and leaves `\cosmo.ver` behind; the second raises the floor, and
`cosmo-upgrade` refuses a signed set of version 0; the loader refuses the disk with version 0
and the live image; version 2 starts on. On the host `test_kernel_elf` reads both notes and
`test_upgrade_parts` finds the number in an image.

## Signed programs: `make test-programs`

`tests/boot/programs_test.py`, with one variable store for all its boots: the image installs itself; a package, a program of one's own, a
script and a changed program run, and `cosmo-programs signed` asks. From the next start the system's programs run, a
package's, one that is installed then, and a dynamic one; not the others, nor what the dynamic loader maps, nor a copy
that was changed since it ran; a program that runs cannot be written to. A signed set without a list is refused by
`cosmo-upgrade`, and a newer one comes in, whose programs run at once. With `\cosmo.run` wiped the setting
stays, and the program that the upgrade replaced no longer runs. Then `/etc/rc`, the ssh server's script and the
console's session are changed: at the next start none of them runs, and the console asks for a login. `cosmo-programs any` changes nothing while nobody
answers, and everything runs after a Y. At last the loader refuses a disk whose archive has no list.

On the host `test_start_programs` meets every state of the firmware's variable with every wish and answer: absent, set,
made by a running system, unreadable; and firmware without variables or a keyboard.

## The display mode: host test `test_display`

`tests/host/test_display.c` (`make host-test`) runs the loader's display
mode decisions (`boot/uefi/display_pick.c`) natively under ASan/UBSan,
because no firmware the boots use offers an EDID (QEMU's OVMF and AAVMF,
Parallels Desktop 27): an EDID 1.3 or 1.4 block's first timing is read,
1.0-1.2's only with the preferred-timing feature bit; a short block, a
bad header or checksum, EDID 2.0, a display descriptor in the timing's
place and a zero size are refused. Pixel layouts: both 8-bit orders and a
5:6:5 bit mask are decoded, a mask with a hole or a missing channel and
`PixelBltOnly` refused. The pick is the first offered mode of the wanted
size that the framebuffer handoff can describe: blt-only and broken-mask
modes ahead of it are passed over. The firmware calls around them
(`display_gop`, `SetMode`, putting the firmware's mode back when the new
one's memory does not fit) run only on firmware with an EDID.

## The boot entry: host test `test_load_option`, and test-install

`tests/host/test_load_option.c` runs `boot/uefi/load_option.c` natively
under ASan/UBSan. Device paths: their length, a node shorter than its
header and a path cut before its end refused; the GPT hard-drive node
behind the controller's nodes, a path through USB removable, an MBR
partition and a whole disk not partitions; one file-path node or two
joined. Load options: the one built is active, described `CosmoOS`, the
node then the file then the end; it, and another tool's entry for the
same partition and file (inactive, the controller's nodes first, optional
data after), match in any case; Windows' boot manager on that partition,
another partition, a whole disk's entry and a cut option do not.
`BootOrder`: the entry first, or right behind another one (last when that
one is not there), and once.

The firmware side runs in test-install's `alongside` stage
(`docs/userland/testing.md`), with a variable store the stage's boots
share: the live system started again with the installed disk attached
must add an entry for the new ESP behind its own, and the disk alone must
say the firmware started it from that entry, on x86-64 and AArch64.
test-mirror's `esp` stage boots two disks again and again and fails when
a boot starts from the other one
(`docs/kernel-services/filesystem/cosmofs/testing.md`).

## Not yet tested

- The boot entry on real firmware (the laptop's, Hyper-V's): the code
  asks nothing of a firmware's variable store that OVMF and AAVMF do not.

- Firmware that rejects loader-defined memory types (the fallback path is
  implemented but only exercised by inspection; OVMF accepts them).
- Firmware that places the framebuffer or the ACPI tables above the top
  of RAM: QEMU's firmware puts both inside RAM, and nothing forces it.
  `make test-platforms` boots 1, 4 and 8 GiB guests (variants `mem1g`,
  `mem4g`, `mem8g`), where the loader image and, on AArch64, the ACPI
  tables sit high in RAM.
- Setting a mode from an EDID on a running firmware: none of the tested
  ones offers an EDID, so every boot logs `no EDID: kept`.
- Real hardware and Parallels. QEMU/OVMF is the defined test platform;
  a hardware boot is a later milestone and will be a manual test until a
  serial-capture rig exists.
- An SPCR naming a 16550, and the DBG2 fallback: QEMU's SPCR always
  names its PL011, so only `COSMOBOOT_CONSOLE_PL011` from the SPCR runs
  in CI. The DBG2 path has run only on Parallels Desktop 27 by hand.
