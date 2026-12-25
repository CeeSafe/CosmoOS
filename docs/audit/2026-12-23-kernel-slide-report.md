# A random address for the kernel (2026-12-23)

Backlog BOOT-1 (roadmap 1.2 C2, 2.0 HW1's first half): the kernel ran at the
address it was linked for, `0xFFFFFFFF80000000`, on every machine and at every
boot. Whoever found a way to make it jump or write somewhere knew where.

## What changed

- The loader runs the kernel somewhere in the gigabyte above that address, on
  a 64 KiB step: about 16,300 places, another at each boot. Modules follow it.
- `boot/uefi/elf.c` is `elf.cee` now. It moves the image by adding the slide
  at the places the kernel's file lists.
- `scripts/kernel-slide.py` makes that list when the kernel is linked, from
  the linker's own relocations, and proves it: the kernel linked again for
  another address has to be the image moved there, byte for byte.
- `random.cee` picks with the firmware's generator, the processor's and the
  cycle counter, whichever there are, and the loader says which.
- `kaslr=off` on the command line, which is signed, runs the kernel where it
  was linked.
- A panic names the kernel's address, and the boot harness takes it off
  before it looks up a function.

The design: `docs/boot/design.md`, "The kernel's address".

## Decisions

- **Relocations from the linker, not a position-independent kernel.** x86-64's
  `-mcmodel=kernel` code holds 26,000 sign-extended 32-bit addresses, which a
  PIE may not have; compiling without them costs a longer instruction each.
  The list is 125 KB in a 3 MB kernel on x86-64 and 13 KB on AArch64, which
  has 3,400 addresses, since its code reaches everything by distance.
- **The proof at every link.** It takes a third of a second. A place missed
  would show only when that code runs, and only at a boot that slid.
- **No change of the boot protocol.** `kernel_virt_base` always said where the
  kernel runs.
- **One call to the firmware's generator**, for the address and for the
  kernel's seed. That call has stopped eleven boots on GitHub since October
  (`docs/testing/flakes.md`), so a second one was not worth having.
- **The direct map stays** at its fixed address: BOOT-14.

## A defect on the way

`elf.c` rounded a segment's end up to a page without looking for the wrap: one
ending in the address space's last page made the span too small, and its bytes
were copied outside the pages asked for. Only a kernel signed by a trusted key
gets there. `elf.cee` refuses it.

## Tests

- `test_kernel_elf`: 60,000 random numbers reach both ends of the window and
  more than 15,800 of its places; at each the listed addresses moved and
  nothing else did. Every rule refuses with its own line.
- The C `elf.c` and `elf.cee`, given the same 1,000,000 files with random
  damage: the same answer and the same image for all, but for the 220 with the
  defect above.
- `fuzz_kernel_elf`: 1.5 million inputs, no failure.
- `make test-security`, stage `kaslr`: three boots, three addresses, and one
  with `kaslr=off`.
- Every boot test runs at a random address now.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 198.8 s, ARM64 250.0 s. `make host-test` passes.
- The user guide's commands pass on x86-64 (`tests/guide/run_guide.py`), without the page on networking, which needs the internet.
- `tools/firmware-rng-probe.py` and its `--old` pass on x86-64.
- The analyser has nothing new to say on either architecture. The fuzz targets run 50,000 mutations each.
- `make test-security` (three boots, three addresses; `kaslr=off`) and `make test-crash` (the addresses in a panic name the right functions) pass on both architectures.

## Gaps

- The direct map, and the bootstrap's page tables in it, are where they were.
- A machine whose firmware and processor have no generator is left with the
  cycle counter. QEMU without `virtio-rng` is one.
- 14 bits stop a guess from working reliably, not from working once in 16,000
  tries; each wrong one is a panic.
