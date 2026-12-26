# SCSI disks of a virtual machine

2026-12-24, branch `virtio-scsi`.

## Before and after

| | Before | After |
|---|---|---|
| A machine whose disk is on a virtio SCSI host (Google Cloud, Proxmox as it comes) | the firmware started the kernel, which then found no disk | starts from it |
| A disk attached to or detached from such a machine while it runs | nothing | `sdb` comes, and goes |
| The installer's CD on AArch64's QEMU machine | not seen by the kernel (it did not need it) | a read-only disk |

## How it is done

[The design](../drivers/virtio/design.md) is under "virtio_scsi". The driver is written
from VirtIO 1.1 and the SCSI standards. Hyper-V's disks speak the same commands over
another channel (`drivers/vmbus/vmbus.cee`); the two share no code, because all but a few
lines of each is that channel's.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 281.5 s, ARM64 365.4 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well: `make host-test`, the guide's pages against the release image on x86-64.
- - `make test-cloud` passed on x86-64 and ARM64 on a tree with this and the later branches of the line in it.
- The analyser has nothing new to say on either architecture.

## Gaps

- It has run on QEMU's host and a simulated one. No machine at Google and no Proxmox has
  run it.
- What it does not do is backlog DRV-34: a disk that grows while attached, several queues.
