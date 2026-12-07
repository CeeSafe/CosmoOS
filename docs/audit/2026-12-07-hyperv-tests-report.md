# The self-tests that failed only under Hyper-V, 2026-12-07

Roadmap 1.2 C1 ran CosmoOS's self-tests on an Intel laptop as a Hyper-V
generation 2 guest for the first time, and six of them failed there and
nowhere else, with a seventh failing now and then (DRV-20, DRV-21, BLK-12,
NET-27 twice, USR-14, MEM-12). The owner asked why, and then for the fixes.
None was a kernel defect: each test assumed something QEMU provides and a
generation 2 VM, or a fast CPU, does not.

## Scope and baseline

Branch `hv-tests` from C1's branch (`c1-cee` at `52f392ad`, #550), whose
Hyper-V boot fixes the laptop needs. Test code only; the CeeSafe rule's gate
holds (each C fix moves or edits lines, or adds a comment to one).

## What each was, and the fix

| Test | Why it failed | Fix |
|---|---|---|
| `pci` (DRV-20) | Generation 2 has no PCI bus (VMBus): no MCFG and no device, and the test asserted a host bridge at 00:00.0 | A machine with no MCFG and no device skips; one with ECAM and nothing found still fails |
| `irq-route` (DRV-21) | x86's periodic test source always programmed the PIT and named IRQ 0; generation 2 has no PIT, so 0 of 5 interrupts came | `arch_test_periodic_irq_start` checks the PIT answers -- an absent one's data port floats to 0xFF, a count no channel loaded with the divisor holds -- and says there is no source; the test's existing skip takes it |
| `blk-submit-unregister` (BLK-12) | Logged at the failure: 10 threads for 9, the extra `blk-timeout`, which the first block device's registration starts; with no disk, that was this test's own device | Both blk tests take their thread baseline after their registration |
| `net-firewall`, `net-tap-release-order` (NET-27) | Both send to 10.0.2.2 through the uplink (QEMU's NIC); generation 2 gives the VM none, so there is no route | Both skip without a default route; under QEMU the uplink's route is up long before them |
| `signal-async` (USR-14) | The parent spins at most 4e7 iterations for a signal the child sends after a 20 ms sleep; at native speed the spin ends in about 15-20 ms. The child then died of its own late signal (status 138). Any fast CPU, not Hyper-V alone | The bound is 1e9: under a second at native speed when nothing comes, and the loop still leaves as the signal arrives |
| `quiesce-straggler` (QUI-4; found by this unit's matrix) | The reader held a fixed 30 ms and the waiter kicks only after 8 ms with it still pending: a waiting vCPU the host did not run for those 22 ms found the period over with no kick (the failing run took 31 ms in all) | The reader holds at least 30 ms and on until a kick has been sent (`straggler_ipis` moves), at most 2 s |
| `vm-replace-race` (MEM-12) | On a fast CPU the hole replacer could finish before the filler thread ran, failing "the filler actually ran" | The replacer goes on until the filler has run, bounded at 100 times its rounds |

## Results

| Where | Result |
|---|---|
| The C1 laptop (Intel i7-4700HQ, Hyper-V generation 2, nested VT-x, two vCPUs), `tools/hyperv-vmx-run.sh` at `44a4932b`, five times | `SELFTEST: PASS (534 tests)` all five times (`vm-replace-race` had failed in two of about ten boots before): `irq-route`, `pci`, `net-firewall` and `net-tap-release-order` skip saying why; `blk-submit-unregister`, `blk-unregister-drain`, `signal-async` and `vm-replace-race` pass |
| QEMU 11.1.3 on the Mac, `make test` at `4f87b90c` | x86-64 and AArch64 PASS; each of the seven runs there (none skips) and passes |

## Validation

The validation matrix at `4f87b90c` (QEMU 11.1.3 on the Mac, ceesafec
0.95.65, each step started at a one-minute load below 10): `host-test`,
`fuzz`, the boots at one, two and four CPUs, `test-smp2`, `test-chaos` and
the release boot passed on both architectures, and x86-64's
`test-harness-retry`. AArch64's `test-harness-retry` failed once on
`quiesce-straggler` (`kicks >= 1`), a test this unit does not touch, and
passed run again alone; its second sighting, attributed to the test's fixed
hold under host load, is in flakes.md and QUI-4, which this unit then fixed (above); the fix's boots: `make test` and `test-harness-retry` on both architectures passed, `quiesce-straggler` with 4 to 6 kicks over 30-31 ms (AArch64's `test-harness-retry` once failed `process-user`'s 15 s bound at a load of 95, the known load flake, and passed run again at 5.5). `make analyze` refused
locally (no reviewed baseline for the Mac's clang): CI's analysis jobs are
the verdict.

## The CeeSafe rule's offset

The unit adds C to `kernel/` (+20 lines: `pit.c`'s PIT check, the blk tests'
moved baseline, `quiesce-straggler`'s hold). With #550 merged it offsets
them itself: `kernel/iommu/pt.c`, the IOMMU page-table walker, is ported to
`kernel/iommu/pt.cee` with the same exports and entry orderings (acquire
loads, release stores). Every default QEMU boot exercises it: each device's
DMA is mapped through it under VT-d and SMMUv3.

Validation of the offset (`04b444df`; `b0936109` only moves its line in
`cee-gen.py`'s list so that it merges cleanly beside #551's): the whole
matrix again, load-gated. Every step passed on both architectures but x86-64
`test-chaos` (`process-user`'s 15 s bound, 18 s at a load of 7.2), which
passed run again alone. On the C1 laptop under Hyper-V, twice:
`SELFTEST: PASS (534 tests)`.

`scripts/cee-share.py --gate origin/main`: no tree has more C to convert
than main.
