# The direct map moves too

2026-12-25, branch `memory-slide`. Backlog BOOT-14.

## Before and after

Before: the kernel ran at a random address since 2026-12-23, but its view of all of memory, the direct map, began at
`0xFFFF800000000000` on every machine and at every boot. A kernel bug that reads or writes at an address of the
attacker's choosing needed nothing else to reach any page.

After: the direct map begins a random number of GiB above that address, at one of some 65,000 places.

## What changed

- `boot/uefi/elf.cee`: `loader_map_slide` picks the place by the upper half of the number that the kernel's address
  came from, so that neither address tells the other. It leaves room for the map below the kernel's arena.
- Both loaders' page tables take the base from there. x86-64's direct map shares the identity map's page
  directories as before, and has a level of its own above them, because it no longer starts on the same 512 GiB.
- The kernel did not change: it has always taken `hhdm_base` from the loader. So an older kernel gets a random
  place from the new loader, and a new kernel works with an older loader, which gives it the fixed one.
- `kaslr=off` turns both off. The loader prints the address, and the kernel's log has it for whoever may read that.

The step is 1 GiB, so the kernel's largest pages still fit and nothing is slower.

## Not hidden

- 16 bits stop a guess from working reliably. A wrong guess is a panic.
- The kernel's arena still begins at `0xFFFFC00000000000`; its blocks are handed out in order.

## Tests

- `test_kernel_elf`: whole GiB, always inside the window for maps of 1 GiB to 64 TiB, spread evenly, and not told by
  the kernel's slide.
- `make test-security`, stage `kaslr`: three boots, three addresses of each kind; with `kaslr=off` the lowest.
- Every boot test runs with the map somewhere else.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 261.9 s, ARM64 311.0 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- In the first of the boots on x86-64 one self-test failed, `timer-cancel-sync`. It was the test's fault, not the map's: the host had stopped the cancelling processor for the 20 ms that the test's callback runs. A pull request of its own corrects it. The boot passed when it ran alone.
- `make test-security` on both architectures.
- The analyser has nothing new to say on either architecture.
