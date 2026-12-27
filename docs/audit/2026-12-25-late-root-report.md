# A root that comes late

2026-12-25, branch `late-root`. Closes BOOT-6.

## Before and after

Before: CosmoOS installed on a USB disk started its live system instead,
wherever the disk was found after the last driver had loaded: behind a hub, or
slow to wake. It said that the disk had no root partition.

After: it waits for the disk, 10 s at most, and starts from it.

## How it is done

The loader tells the kernel the GUID of the partition it was read from
([design](../boot/design.md), "A disk that comes late"). That disk has to come,
so its absence is worth waiting for, and its presence without a root partition
is a live image's and is not: the live system starts as fast as before from any
disk that is there. From a USB stick it now waits for the stick.

A machine whose boot disk has no driver here waits the 10 s for nothing, and
starts the live system then.

## Validation

`make test-install` has a new stage: the installed disk, and then the live
image, on QEMU's USB behind its hub, whose driver finds the disk after the
others are in. On the kernel before this one the installed disk starts the live
system there.

- Whole boots with four CPUs under QEMU: x86-64 218.3 s, ARM64 282.4 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `make test-install` on both architectures.
- The analyser has nothing new to say on either architecture.
