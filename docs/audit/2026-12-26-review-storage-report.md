# What a review found in drivers, file systems and tools

2026-12-26, branch `review-storage`, on `review-kernel`. Backlog DRV-41, BLK-14, NET-40,
BOOT-18, USR-19.

The second half of what the automatic reviewer found in pull requests 704 to 726;
[the first](2026-12-26-review-kernel-report.md) is the kernel's. Each comment was checked
against the code first.

## Before and after

| Where | Before | After |
|---|---|---|
| `virtio_scsi`, a full ring (706) | A request that did not fit went back to the list. If the last ones had completed in between, nothing sent it again. | The timer does. |
| `virtio_scsi`, a small ring | A disk took as many pieces as the host's `seg_max`, also where the ring has fewer places: such a request never fit. | At most the ring's places less two. |
| `virtio_scsi`, REPORT LUNS | Any failure meant "one unit", so a transport error dropped the target's other disks. | Only "no such command" does, where the target has disks. |
| `virtio_scsi`, removal | It waited for the worker first, which may wait for a disk's partition table from a device that has stopped answering. | The device is reset first, and what it had is answered. |
| `virtio_scsi`, clocks | A completion on a processor whose clock is a little behind counted as very late, and failed what should have been sent again. | The difference stops at 0. |
| Loop devices (718) | An open partition did not count: the disk went away under it. A mounted one that was the last to go did not tell the disk, which stayed with its file. | A partition counts as its disk. |
| Raw sockets (720) | One connected to 255.255.255.255 sent there also after `SO_BROADCAST` was taken back. `SO_PROTOCOL` of an ICMPv6 one was 1. | It asks at each send. 58. |
| Cloud metadata (705) | `0 CR LF CR LF` at the end of what had come was the end, though a chunk may hold those bytes. A reset was the end of an answer without a length. | The chunks are walked. A reset is an error. |
| USB mice (721) | A descriptor that describes two reports in turns lost the buttons of the first. | Each report is read for by itself; the lowest number with motion both ways counts. |
| ISO 9660 (707) | A link with pieces and a wrong text leaked the list of its pieces. | It is freed. |
| Secure Boot (723) | `VERIFY_BOOT=0` images had a signed loader that checks nothing. | It is never signed. |
| `make` (709) | `make reproducible` built both trees' GNU make in one place, and compared a file with itself. | One place each. |
| `tcc` (709) | The change that keeps `/dev/null` a device had no probe. | `tools/cc-devnull-probe.py`. |
| Three probes (715, 716, 719) | They passed when their self-test had, also if the boot stopped later. | They want the run's own verdict too, and with `--old` a run that went to its end. |

## Tests

- New cases in `test_virtio_scsi`, `test_loopdev`, `test_disknodes`, `test_socket`,
  `test_metadata` and `test_usb_hid`.
- `tools/review-fixes-probe.py`: every test passes; with `--old` each fix is undone, and its
  own test fails.
- Whole boots with four CPUs under QEMU: x86-64 243.9 s, ARM64 302.7 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- Passed as well, on release kernels and both processors: `make test-cloud`, `make test-security` and `make test-pci-hotplug`; and `make host-test`, with every fuzz target for 1,000 runs.
- `tools/review-fixes-probe.py`: every test passes; with `--old` each of the fixes is undone by itself and its own test fails. `tools/cc-devnull-probe.py` passes on both processors, and with `--old` too: without the compiler's patch `/dev/null` is an ordinary file after `cc -o /dev/null`.
- The analyser has nothing new to say on either architecture.

## Gaps

- The ISO 9660 leak has no test of its own: no image of the tests has a link in pieces.
- 27 older probes read self-test lines alone, as the three did.
