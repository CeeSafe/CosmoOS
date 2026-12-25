# Programs below 4 MiB (2026-12-23)

Found by running clang 19 and lld on the system: both work, and the program they
made did not start.

```text
process: exec 'h' rejected: PT_LOAD outside the user address range
```

## Finding

A program that is not position-independent has its addresses from the linker.
GNU ld puts one at 4 MiB on x86-64, which is where the user window started. lld
puts it at 2 MiB, on both architectures, so everything lld links that way was
refused, `clang -static -fuse-ld=lld` among it.

## What changed

- The user window starts at 64 KiB, the first address Linux gives a program
  (`vm.mmap_min_addr`). The null page and the 15 after it stay out of reach for
  good, for a null pointer to a structure faults with an offset of up to 64 KiB.
- `mmap` takes such an address too. Without one, mappings go where they went.

## Tests

- `lxlow`, in every boot test: linked by lld with no script at 2 MiB, it checks
  its text, its data and its zeroed memory, has the kernel fill a buffer there,
  and maps memory at 64 KiB. It passes on Linux 6.18.
- `uaccess` (self-test): the last byte below the window is refused.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 193.7 s, ARM64 233.1 s. `make host-test` and `make test-net-login` pass.
- The analyser has nothing new to say on either architecture.

## Gaps

- A null pointer with an offset between 64 KiB and 4 MiB used to fault for
  certain, and now does only when nothing is mapped there. Nothing is, unless the
  program is linked there or asks for it.
