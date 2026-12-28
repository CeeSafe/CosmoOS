# Signals to Hyper-V, 2026-12-28

Branch `vmbus-signals`, from main `4c8e3e38` (tested on `6b7ca73a`). Backlog DRV-43, and DRV-26: the network adapter's first runs on a real
Hyper-V. Scope: when `drivers/vmbus/vmbus.cee` signals the host.

## The defect (DRV-43)

Two CosmoOS machines under Hyper-V (generation 2, Windows 11) copied a disk from one to the other. The transfer stood
still for about five seconds, went on, and stood still again; 1 MB over SSH took 5 s.

A capture on the host's switch and the guest's own counters showed the same: the packets were in the guest's ring, and
the host did not read it. More transmit slots (256 for 64) changed nothing. `ringWrite` signalled the host
(HvSignalEvent) for every packet. The host asks for a signal only when it has read a ring empty, and says in the ring's
header (the interrupt mask) when it wants none. A guest that sends many more is not served for a while.

## The decision

`ringWrite` signals only if the host had read everything before the packet, and does not mask signals. The write index
is stored first, and the mask and the read index are loaded after it, all sequentially consistent: the host clears its
mask and then looks at the write index again, so that one of the two sees what the other wrote. Disks (`storvsc`) use
the same function.

With it 1 MB over SSH took 0.21 s, and a disk's copy ran at 27 MB/s, on the same machines.

## Tests

- `test_vmbus`, "signals": 64 frames while the host does not read take one signal, a masked ring takes none, and a ring
  that was read empty takes one again; all frames arrive. It fails on main.
- `tools/vmbus-signals-probe.py`, and `--old`.

## Validation

- `make host-test`, `make cee-check`, `scripts/check-docs.py`, `scripts/cee-share.py --gate origin/main`.
- `tools/hyperv-vmbus-test.sh` on a Windows 11 host, two CPUs, 4 GiB: `vmbus: PASS` (disk, CD, scratch disk, the
  adapter's link and its DHCP lease). This closes DRV-26.
- The self-tests on that host: `SELFTEST: PASS`, 555 tests; no panic in either log.
- Release build for x86-64, debug build for AArch64.
- Not run: the QEMU matrix. QEMU has no VMBus, and nothing else calls this function; CI boots both architectures.

## Gaps

- `netvsc` drops a frame when its 64 slots are full (13,661 of 87,128 in `net-nicbench` on Hyper-V): DRV-44.
- `make -j8 host-test` fails in a tree where nothing was built, on main too: TEST-51.
- Why the host waits about five seconds is concluded from its behaviour; its code was not looked at.
