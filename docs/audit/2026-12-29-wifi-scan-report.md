# Wi-Fi: scanning

2026-12-29, branch `wifi-scan`, on `wifi-groundwork`.

The second unit of backlog DRV-48 (the owner's laptop, an MSI GE60 2PC with an Intel 3160). Wi-Fi is two halves: one
knows a chip, the other is the same for every chip. This unit is the second half as far as listing the networks in
range, and the command that shows them. It has no driver: the Intel adapter's is the next unit, and with the two the
adapter can be tried on the laptop before anything of joining is written.

## What is done

**The Wi-Fi layer** (`kernel-services/network/wlan.cee`). A driver registers its adapter and the layer makes its
interface, `wlan0` or `wlan1`, with no link, so nothing asks for an address on it and boot does not wait for it. A
driver is asked one thing in this version, `scan`, in thread context; it gives every management frame it receives
(`wlan_rx`, from any context) and says when the chip is through its channels (`wlan_scan_done`). A scan ends by the
driver's word, by its errno, or after twenty seconds, so a chip that hangs does not leave an adapter "scanning". The
networks heard are kept, 32 for an adapter, two minutes each, the one heard longest ago dropped for a new one.

**An address that comes later** (`wlan_address`). Intel's chips keep their address where only their firmware reads it,
and the firmware's file cannot be read when a module loads at boot. A driver may register with no address: the adapter
has its name and can scan, and gets its interface when the driver knows the address. The interface cannot be made
before and corrected, since its IPv6 link-local address is derived from the hardware address at registration.

**A probe request's rates.** A chip that sends its own probe requests is handed the frame's body. The driver is given
the two rates elements with each scan, one for each band, because which rates this version's station offers is the
layer's to say; the header and the name are the driver's, which knows the chip's address and how the chip fills in the
name.

**Beacons** (`kernel-services/network/wlanparse.cee`). A beacon or probe response becomes a `wlan_bss`: the access
point's address, the name, the channel, the rates, and what its RSN element says (IEEE 802.11-2020, 9.3.3 and 9.4.2;
the choices follow OpenBSD's `ieee80211_parse_rsn`). Each network is given a word a person reads (`open`, `wep`, `wpa`,
`wpa2`, `wpa2/wpa3`, `wpa3`, `enterprise`, `other`) and whether this version will be able to join it: open, or WPA2
with a passphrase and CCMP. A network with TKIP alone or WEP is listed and marked; they are not planned. Everything in
a beacon is written by a stranger, so every length is checked against what is left of the frame (invariant N37).

**`/dev/net/wlan`**. Text both ways, root's alone: `scan` written, the state read, a line for each adapter and for each
network. A program that reads it must take a line it does not know as nothing, so joining can add lines.

**`wifi`** (`userland/system/wifi.cee`). The adapters and their networks as a table, the strongest first; `wifi scan`
scans first. A network's name is printed with every control byte as `?`, since a stranger chose it. Exit status 1 when
there is no adapter or the scan failed.

**The C gate.** `wlan_floor.c` holds the five exports. `cksum_floor.c`'s one export moved into `mbuf_floor.c` and the
file is gone, which pays for it: `python3 scripts/cee-share.py --gate` against `wifi-groundwork` and against `c28ac20`
finds no tree with more C than before.

## Tests

`tests/host/test_wlan.c`, ten tests, with a driver that is one function recording what it is asked: no adapter; an
adapter that comes and goes; commands; a scan and each way it ends, with a waiter and without, a signal, an adapter
taken away under a waiter; twenty-one networks' security and whether each can be joined; a network's fields and a
frame's header; what is no network (a beacon cut at each of its lengths); the networks kept, aged and replaced; an
adapter whose address comes later; the rates elements a driver is handed.

`tests/host/test_wifi.c`, four tests: the command whole against a state the test writes: the table, names (a hostile
one among them), each state of an adapter, and what is refused.

`tests/fuzz/fuzz_wlan.c`: the two decoders on what a fuzzer makes of seven seeds, each input in a buffer of exactly
its size, with invariant N37's bounds asserted on whatever is accepted.

`test-net-login`, stage g: on a booted system the node is there and root's alone, its state is empty, and `wifi` says
that there is no adapter. That is all a boot can test: QEMU has no Wi-Fi adapter.

## After review

Two findings of the review on the pull request, both right, fixed in a second commit:

- **A time that could go backwards (a kernel panic).** `report()` read the clock before it took the adapters' lock and
  subtracted each network's `seen_ns` from it, and `expire()` subtracted a scan's `since_ns` the same way. A frame
  heard, or a scan begun, by another thread between the read and the lock has the later stamp; CeeSafe's subtraction
  is checked, so the difference was an overflow, which in the kernel is a panic. The clock is now read under the lock,
  and every elapsed time goes through `since()`, which is nothing when the stamp is the later one (as timer.h's
  `clock_delta_ns`). Test: `test_scan` reads the state, the networks and starts a scan with a clock three seconds
  behind the frame's and the scan's; before the fix that aborts the test in the checked subtraction.
- **A scan's failure lost to its waiter.** A program that waited for its scan read the adapter's last error when it
  woke, and only if the adapter's current scan was still its own; another program that began the next scan between
  the chip's answer and the waiter's wake made the waiter return success for a scan that had failed. The adapter now
  keeps which scan its last error belongs to (`ended`), and the waiter returns that error when the scan is its own.
  Test: `test_scan` has the chip fail a scan and another program begin the next one before the waiter runs again;
  the waiter is told -EIO (with the old return line it is told that the scan went well, and the test fails).

Checked again after the fix: `make host-test`, `make cee-check`, the analyzer gate, and the debug boots of both
architectures.

## Validation

Run where this was written, a four-CPU x86-64 Linux machine without KVM, with clang 18.1.3 and QEMU 10.0.13 built from
its source (boots are emulated, and other builds ran beside them, so the times say nothing about the system):

- `make host-test`: every test passes. `make fuzz FUZZ_RUNS=50000`: no failure. `make cee-check`: the generated files
  match their sources. `make check-docs`. `python3 scripts/cee-share.py --gate` against `wifi-groundwork` and against
  main.
- x86-64, debug: `make test` with four CPUs (385 s), `test-smp2` (235 s), `test-smp1` (219 s), `test-chaos` (321 s),
  `test-harness-retry` (304 s), `test-crash` (228 s); the network harness passes in each. Release: build and
  `make test` (21 s).
- AArch64, debug: build, `make test` with four CPUs (361 s), `test-smp2` (269 s), `test-smp1` (229 s), `test-chaos`
  (386 s), `test-harness-retry` (313 s). Release: build and `make test` (30 s).
- `make BUILD=release test-net-login` on x86-64, as CI runs it, with OpenSSL 3.5 for its certificates: every stage
  passes, stage g's Wi-Fi checks among them, but stage c, which fetches by a name on the internet and is skipped on
  a machine that resolves no outside names.
- `make analyze` on both architectures: the one new finding is the analyzer's usual one for a boxed value, here the
  adapter's (`ceeB_XS4WnifS10KernelHeap` in `wlan.c`): the box is what the interface is given as its driver's argument, and
  `wlan_unregister`, or a registration that fails, takes it back and drops it. It is added to the baseline for CI's compiler in `tools/analysis/`, and with it this
  machine's findings are all in that list. The gate itself stops here before comparing, because the baseline is
  reviewed for CI's compiler and not for this machine's clang 18; the list for the other compiler the file carries
  is left as it was, since nothing here can produce its findings.

Left to branch CI: the analysis gate with its own compiler, the reproducible build, and the acceptance tests that a
pull request runs.

## What could not be tested

No frame in these tests came from a real access point, and no real chip drove the layer: the first of both is the
Intel adapter on the owner's laptop, with the next unit's driver. The laptop is on the owner's network and was not
reachable from where this was written.
