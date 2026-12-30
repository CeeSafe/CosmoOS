# Wi-Fi: the Intel 3160's driver, scanning

2026-12-29, branch `wifi-iwm`, on `wifi-scan`.

The third unit of backlog DRV-48. The owner's laptop, an MSI GE60 2PC, has an Intel Dual Band Wireless-AC 3160
(`8086:08b3`), and nothing drove it.

## Before and after

| | Before | After |
|---|---|---|
| The laptop's Wi-Fi adapter | not driven | found, listed as `wlan0`; with Intel's firmware file in place, `wifi scan` starts it and lists the networks it hears |

"After" is what the tests here show against a simulated chip. **No real adapter has run this driver yet**: the laptop
is on the owner's network and was not reachable from where this was written. Trying it there is the next step, before
anything of joining is built on it.

## How it is done

`drivers/network/iwm.cee` is a module in CeeSafe, the chip's half of Wi-Fi; the half that knows 802.11 is
`kernel-services/network/wlan.cee` ([the driver](../../drivers/network/README.md)). The hardware's behaviour is taken
from OpenBSD's `iwm(4)` (`if_iwm.c`, `if_iwmreg.h`), cross-checked against FreeBSD's `iwm(4)`; each sequence in the
code names the function it follows. Linux's driver was not read.

**The firmware.** The chip runs a program of Intel's that its driver hands it at every start. The driver reads it from
`/lib/firmware/iwm-3160-17` (`firmware_load`), which is Intel's `iwlwifi-3160-17.ucode` under OpenBSD's name for it.
Intel publishes the file under a licence of its own; whether a CosmoOS image carries it is the owner's to decide, and
this unit puts it in none. Without it the adapter is listed and a scan fails with `-ENOENT` and a line that names the
file.

**Started at the first scan.** The file is on the disk, and the disk's root is not there when modules load, so probe
only maps the chip, gets its memory and its MSI, and registers the adapter with no address. The first scan runs
OpenBSD's `iwm_init`: the init program once, for the address and the channels in the chip's own memory; the init
program again, for the radio's calibration; then the regular program, which is handed the calibration's results and
configured. Then the address is told to the Wi-Fi layer (`wlan_address`), which makes the interface.

**One firmware.** Intel's files describe what they expect of a driver in flags. This driver does what version 17 for
the 3160 expects and no more, so a file that asks for something else (the older numbering of queues, the newer scan
interface, a second processor's program, paging, a scan request of another size) is refused with a line that says
what, and the chip is left alone.

**Scanning.** The chip scans by itself (`iwm_lmac_scan`): every channel its memory allows, listening only unless a
network is asked for by name, as OpenBSD does. The driver hands on every management frame with a good checksum, its
channel and its strength, and says when the scan is over.

**When it fails.** An error from the firmware or the hardware, or the radio's switch, stops the chip and ends a running
scan with `-EIO`. The next scan starts the chip from the beginning. A start that fails at any step leaves the chip
stopped and the firmware's memory given back.

## How the interface was checked

The simulated chip and the driver were written by the same hand from the same BSD sources, so they could share a
mistake. Three things are independent of that hand:

- **The numbers.** Every register, command number, flag and structure offset in the driver (about 400) was produced by
  compiling OpenBSD's `if_iwmreg.h` and printing the values, not copied by reading; a second program compared the
  registers that are computed (the per-queue and per-channel ones) with the header's macros.
- **Intel's file.** With `COSMO_IWM_FIRMWARE` naming `iwlwifi-3160-17.ucode`, `test_iwm` runs every test with the real
  file in place of the made one: the driver accepts it, finds both programs, hands the simulated chip their sections
  byte for byte up to the mark that ends the first processor's, and reads its calibration triggers. That found one
  thing: this file holds its version plainly (17) where older ones pack it into a byte, and the driver printed 0.
- **A second reading.** A reviewer that had not written the driver compared it with `if_iwm.c` function by function:
  the constants, the power-up and stop, the firmware's loading, the command path, the init flow and every payload of
  `iwm_init_hw`, the chip's memory, the scan request, the interrupt handler and the received frames. It found no wrong
  register, bit, offset, size or order. It found five places where the driver was stricter than OpenBSD's: it failed a
  start on a set-up command's "failed" mark, which OpenBSD reads only on the answers it uses; it waited for the smart
  FIFO command's answer, which OpenBSD does not; it failed on the thermal backoff's result, which OpenBSD drops; it
  refused a first word of an unknown size; and it bounded a frame by its packet's stated length where OpenBSD bounds it
  by the buffer. On a chip nobody here has seen, stricter than the driver that is known to work is a risk with no gain,
  so each now does what OpenBSD does, with a line in the log, and has a test. The scan request's and the chip's
  memory's answers stay checked.
- **Faults put in.** See below.

What is not independent: the order and the contents of the commands. The simulated chip checks each against what the
test's author read in `if_iwm.c`. FreeBSD's or OpenBSD's own driver was not run over the simulated chip, as was done
for `gve` and `ena`: `if_iwm.c` needs its system's 802.11 stack around it. The real firmware's answer is the check that
counts, and it is the laptop's to give.

## Tests

`tests/host/test_iwm.c`, eleven tests, in `make host-test` under the sanitizers. The chip is simulated at its registers:
it sleeps unless it was woken, takes firmware only through the service channel, starts only what is a program of the
file, and answers a command only when the command is what the firmware's interface describes. It counts as misuse an
inner register touched while it may sleep, DMA outside the driver's memory, a command before the scheduler and its
queue are set up, a receive pointer that is no multiple of eight, and a scan request with any field other than
`iwm_lmac_scan`'s.

- found and removed without a start: nothing is loaded, nothing is left;
- the first scan: the whole start, every command in order, the address and the channels, then frames heard (a short
  one, a long one, one with a bad checksum, forty in a burst), the scan's end, a second scan without a restart, a scan
  by name;
- 1,000 frames around a ring of 256 buffers, none lost and none twice;
- the three layouts of the firmware's first word, a machine with PCIe LTR on, a radio with one band, a file with the
  older flags;
- no firmware file, and the next scan with it;
- eighteen files that are refused, each with its line;
- twenty-one faults while starting (the chip not ready, a piece of firmware lost, the firmware silent or unwell, a
  command unanswered or refused, the chip's memory empty, the calibration unfinished or too large, the radio switched
  off): each fails with its errno, leaves the chip stopped, and the next scan works;
- the firmware, the hardware and the radio's switch failing during a scan, and the restart;
- where OpenBSD's driver goes on, this one does: a set-up command whose answer is marked as failed, the answer OpenBSD
  does not wait for, the one it does not look at, a first word in a layout newer than this driver, and a frame whose
  packet does not count its status word;
- every allocation of probe failing in turn, no MSI, no BAR, no place in the Wi-Fi layer, with nothing left held;
- removal during a scan, and a chip whose DMA does not stop, whose memory is kept.

## Tests that were tested

Twelve faults were put into the driver, one at a time: the switch for the chip's extended memory left off, the
calibration not handed on, a scan that asks where it should listen, the receive ring one short, a scan not ended when
the firmware fails, the scheduler's byte count not written, a frame with a bad checksum passed on, the wrong antenna's
strength, an inner register written with the chip asleep, a channel's count wrong, the interrupts not masked again
when the chip dies, and the receive pointer not rounded to eight. The tests found ten. The eleventh changes nothing:
the interrupt handler has masked them already. The twelfth was missed, and the simulated chip checks the pointer now.

## After review

Three findings of the review on the pull request, all right, fixed in a second commit. Each has a test that fails on
the driver as it was (checked by running the new test against the first commit's `iwm.cee`).

- **Memory freed that the chip might still write.** `stopDevice` says whether every transmit DMA channel went idle,
  and `iwmRemove` keeps the DMA memory when it did not. The stops at a failed start and before a restart threw that
  answer away and cleared `powered` and `dma`, so the stop at removal found nothing to ask, answered "idle", and the
  memory was freed. A stop that could not see the channels idle is now remembered (`unstopped`) until a later stop
  does see them idle, and every stop answers from that. Test (`test_remove`): the chip dies, the next scan's stop
  finds the channels busy, the start then fails for want of the firmware's file, and removal keeps the memory; with a
  successful start and a clean stop in between it is freed as before.
- **No ordering between the stores to DMA memory and the register write that hands them over.** On AArch64 a store
  to the command's buffer or its descriptor may still be on its way when the write to the chip's register is done
  (the other drivers call `dma_sync_for_device` there, which is the barrier). `ordered()` does it before the command
  queue's write pointer, before a piece of firmware's channel is enabled, and before the receive ring's write pointer
  is moved. The simulated chip now refuses each of those three without an ordering since the last one (`bell()`),
  which fails nearly every test on the old driver.
- **The address told once.** A layer that could not make the interface when the driver told it the adapter's address
  (no memory) was never told again, and the adapter stayed without an interface until the driver was loaded again.
  The driver now tells it at every start until the layer has taken it (`addressed`). Test (`test_probe_failures`):
  refused twice, then taken, then not told again.

Checked again after the fix: `make host-test`, `make cee-check`, the analyzer gate, and the debug boots of both
architectures.

## Validation

Run where this was written, a four-CPU x86-64 Linux machine without KVM, with clang 18.1.3 and QEMU 10.0.13 built from
its source (boots are emulated, and other builds ran beside some of them, so the times say nothing about the system):

- `make host-test`: every test passes. `make fuzz FUZZ_RUNS=50000`: no failure. `make cee-check`: the generated files
  match their sources. `make check-docs`. `python3 scripts/cee-share.py --gate` against `wifi-scan` and against main.
- x86-64, debug: `make test` with four CPUs (608 s), `test-smp2` (244 s), `test-smp1` (209 s), `test-chaos` (367 s),
  `test-harness-retry` (433 s), `test-crash` (265 s); the network harness passes in each. Release: build and
  `make test` (22 s).
- AArch64, debug: build, `make test` with four CPUs (323 s), `test-smp2` (252 s), `test-smp1` (224 s), `test-chaos`
  (363 s), `test-harness-retry` (352 s). Release: build and `make test` (27 s).
- `make BUILD=release test-net-login` on x86-64, as CI runs it, with OpenSSL 3.5 for its certificates: every stage
  passes but stage c, which fetches by a name on the internet and is skipped on a machine that resolves no outside
  names.
- AArch64's `make test` failed once before it passed: the kernel's own self-test `epoll-scale`, which holds the
  time of a wake-up against a bound, missed it while two other builds and another emulated boot ran on the same four
  CPUs. Nothing of this unit is in its path; run again with nothing building beside it, it passed, and that is the
  time above.
- `make analyze` on both architectures: the new findings are the analyzer's usual one for a boxed value, three times
  (`ceeB_XS3IwmS10KernelHeap`, and the two locks boxed inside it, in `iwm.c`): probe's box is the device's driver
  data, and remove takes it back and drops it. They are added to the baseline for CI's compiler in
  `tools/analysis/`, and with them this machine's findings are all in that list. The gate itself stops here before
  comparing, because the baseline is reviewed for CI's compiler and not for this machine's clang 18; the list for the
  other compiler the file carries is left as it was.

Left to branch CI: the analysis gate with its own compiler, the reproducible build, and the acceptance tests that a
pull request runs.

## What has not been tried

**The adapter itself.** Everything a real chip and Intel's firmware do beyond what OpenBSD's code shows is unknown
here: timing (the waits are OpenBSD's), the radio's switch, a laptop's power management, and what the firmware says of
a command it does not like. The first try on the laptop needs the build with this module, Intel's file at
`/lib/firmware/iwm-3160-17`, and the kernel's log of `wifi scan`.

Not in this unit: joining a network, data, power saving, and the other chips of the family.
