# Roadmap 2.0 VM5, fourth PR: guest memory above 4 GiB, 2026-12-09

VM5 ends with Windows 11, which asks for 4 GiB of RAM. On a PC the
32-bit PCI window and the firmware sit below 4 GiB (CeeVM's Q35: the PCI
window from 2 GiB, ECAM at 0xB0000000, the flash ending at 4 GiB), so a
guest's RAM beyond 2 GiB lives above 4 GiB. This kernel took guest memory
only inside a 4 GiB guest-physical window. Its other limit, 512 MiB of
guest memory a process may give by default (`COSMO_RLIMIT_VMEM`), is an
rlimit a privileged process can already raise, and CeeVM's engine now
does. A region's page array is one allocation (at most 4 MiB, so 2 GiB
of pages); CeeVM gives the RAM above 4 GiB in 1 GiB regions.

## Scope and baseline

Branch `vm5-memory` from main at `ee821ae4` (#568). The new kernel code
is CeeSafe.

## What changed

| Change | Where |
|---|---|
| The guest-physical window is 64 GiB on x86: EPT and NPT walk four levels, far beyond it. AArch64 keeps 4 GiB: its stage-2 walker indexes by the CPU's IPA size without checking an address against it, so a wider window could alias entries on a CPU with a narrow IPA range. The limit moves to `hv_internal.h`, the header of its only users | `kernel-services/virtualization/hv_internal.h`, `kernel/include/kernel/hv.h` |
| `hv-mem-protect` also adds regions at 4 GiB and just under 64 GiB, writes and reads them, unmaps and maps them again for the guest, and finds a region across the limit refused | `hvtest_x86.cee` |
| `hv-probe` ported to CeeSafe | `kernel-services/virtualization/hvprobe.cee`, `hvtest.c` |
| `hyperv-vmx-run.sh --memory GiB`: the Hyper-V VM's memory, for a large guest of the kernel's own (applied only when given) | `tools/hyperv-vmx-run.sh`, `.ps1` |
| The page cache's hash grows with the file: it had 32 buckets whatever the file's size, so filling a 2 GiB memory file (CeeVM's guest RAM, 524,288 pages) walked chains of thousands per page and never finished. Now a table of up to 2^19 heads, grown eightfold when the chains average four, rehashed in place; the `pagecache` self-test writes 2,100 pages, finds the table grown, reads them back and truncates | `kernel/include/kernel/pagecache.h`, `kernel-services/vfs/pagecache.cee`, `vfstest_base.cee` |
| Backlog VIRT-13: a Linux guest under CeeVM on Hyper-V sometimes stops advancing time at 1.5-1.8 s | `docs/backlog.md` |
| Design and testing docs | `docs/kernel-services/virtualization/` |

## Tests

| Check | Where | Result |
|---|---|---|
| `scripts/matrix.sh` (29 targets) at `e62e7b72` (before the rebase onto #568) | mini, Debian | 27 PASS; `test-chaos-aarch64` and `test-harness-retry-aarch64` failed on `process-user`'s 15 s bound (17.2 s and 17.1 s), which #568 widened; this branch now sits on #568 |
| `tools/hyperv-vmx-run.sh` (Hyper-V nested VT-x): 541 self-tests, `hv-mem-protect` with the high regions and the grown `pagecache` among them | mini | PASS |
| `tools/hyperv-vmx-run.sh`, the same, before the page cache change | laptop (i7-4700HQ) | PASS |
| CeeVM's cosmoengine, a 2560 MiB guest: OVMF with the host variable service and the TPM, Linux's e820 lists `0x100000000-0x11fffffff` as RAM, `Memory: 2385352K/2617904K available`, boots to `Linux x86_64` | laptop, Hyper-V 4 GiB, 4 vCPUs | PASS |
| The same with a 5120 MiB guest: e820 `0x100000000-0x1bfffffff`, `Memory: 4959044K/5239344K available`, boots to `Linux x86_64` | mini, Hyper-V 8 GiB, 4 vCPUs, at 63195abe | PASS on the second run; the first stopped advancing time at 1.97 s after the memory was found (VIRT-13) |
| `scripts/cee-share.py --gate origin/main` | Mac | PASS |

## The CeeSafe rule

No tree has more C to convert than main
(`scripts/cee-share.py --gate origin/main`): the window's lines moved
from `kernel/` to `kernel-services/`, where `hv-probe`'s port takes out
more than they add.

## Not done

- AArch64's window: a check of the IPA against the CPU's size in the
  stage-2 walker would let it grow too.
- VM5's next steps: NVMe and xHCI for x86, a display, Windows 11's
  install.
