# Wi-Fi: `wifi join`

2026-12-29, branch `wifi-command`, on `wifi-iwm-join`.

The sixth unit of backlog DRV-48. The kernel could join a network when `join` was written to `/dev/net/wlan` with a
name and a passphrase in hexadecimal; nothing made that something a person does, and nothing joined at a start.

## Before and after

| | Before | After |
|---|---|---|
| Joining | `echo join 486f6d65 ... > /dev/net/wlan` | `wifi join Home`, with the passphrase asked for |
| After a restart | not joined | the first kept network in range is joined by the service `wifi` |
| `wifi` | adapters and networks heard | also what each adapter has joined, is joining, or why it is not joined |

## How it is done

All of it is in `userland/system/wifi.cee` ([the command](../userland/design.md)).

**`wifi join NAME [PASSPHRASE]`** reads the state, listens first when no access point of that name was heard, and
decides from the state what the network wants: nothing, a passphrase, or more than this version can do, which is said
before anything is asked. Only what the first adapter heard counts, since the kernel joins with the first adapter
when none is named. The passphrase is the one on the command line, or the one kept, or is asked for on the
terminal, with the echo off from before the prompt until the line is read; the keys are read one at a time there,
so that Ctrl-C gives the prompt up and leaves the terminal as it was. Then one write of `join` to the node,
which returns when the network is joined or will not be, and the kernel's errno is put in words.

**Kept.** `/etc/wifi.conf`, mode 0600, written whole beside the old file and renamed over it: a line for each
network, its name and passphrase in hexadecimal, the last joined first, sixteen at most. The passphrase itself is
kept, not the key made of it: the kernel makes the key at each join, and what protects the file is that it is
root's. `wifi forget NAME` takes a line out.

**At a start.** `wifi up` joins the first kept network that is heard and can be joined, and looks three times, since
a driver or an access point may be a moment behind a start. It is run once by the service `wifi`, whose definition
the image carries in `/usr/share/svc` and does not start; the first `wifi join` that keeps a network copies it to
`/etc/svc`, the way a person switches a service on. A machine that keeps no network, has no Wi-Fi in its kernel or
has no adapter gets silence and status 0, so the service is never what fails a start.

**`wifi`** prints a line under each adapter for the network it has joined (with its channel and strength), is
joining, or is not joined to, with the kernel's reason in words.

Once joined, the interface has a link, and the kernel's DHCP client configures it as it does a cable's; nothing of
that is new here.

## Tests

`tests/host/test_wifi.c`, seven tests (three new), with the node, the files and the terminal the test's:

- joining: an open network and one with a passphrase; where the passphrase comes from, and that a kept one is used
  without asking; the terminal's echo off while it is typed and on again after, also when the passphrase is refused
  as too short; a network listened for first, not there, or not joinable; two access points of one name; each
  refusal of the kernel's in words, with nothing kept; the seventeenth network; a file that cannot be written; the
  service switched on once, and not made up where the image has none;
- leaving and forgetting, and a file with lines that are no network's;
- a start: nothing kept, no Wi-Fi, no adapter, the first in range, the next when one refuses, three looks, a kept
  network whose security changed, a missing firmware file.

`test-net-login`, stage w, on a booted system without an adapter: `wifi up` does nothing and says nothing; `wifi join`
and `wifi leave` say there is no adapter and keep nothing; the service's definition is where it should be; `wifi up`
with a network kept is still status 0; `wifi forget` forgets once.

## After review

Two findings of the review on the pull request, both right, fixed in a commit after the first. Each was planted
again in the fixed code and found by `tests/host/test_wifi.c`.

- **Two adapters.** `wifi join NAME` looked for the network among what every adapter heard, and the kernel joins with
  the first adapter. A network only the second adapter heard was asked for with the first: a passphrase was asked for
  and the join then failed, or the wrong kind of network was assumed. Only the first adapter's part of the state is
  read now. Test: two adapters, a name the first hears as open and the second as WPA2 (joined open, nobody asked), and
  a name only the second hears (listened for, then "no such network is in range").
- **Ctrl-C at the passphrase prompt.** The echo was off while the passphrase was typed, and Ctrl-C there ended the
  program by a signal with the echo still off: the shell afterwards showed nothing that was typed. The prompt now
  reads keys one at a time with the signal keys off (no `ICANON`, no `ISIG`), so Ctrl-C and Ctrl-\ are keys that give
  the prompt up, with the terminal restored and nothing asked of the kernel or kept. The line's editing is the
  prompt's own then: erase, kill (Ctrl-U) and the end of input (Ctrl-D), as the terminal has them. Test: each of
  those keys, and that the three flags go off together and come back together.

Found on the way and left as it is: `userland/lib/secret.c`, which the system's other prompts use and whose way this
prompt followed, has the same gap (Ctrl-C there leaves the echo off). It is in main and no part of this work.

## Validation

Run where this was written, a four-CPU x86-64 Linux machine without KVM, with clang 18.1.3 and QEMU 10.0.13 built from
its source (boots are emulated, and other builds ran beside some of them, so the times say nothing about the system):

- `make host-test`: every test passes. `make fuzz FUZZ_RUNS=50000`: no failure. `make cee-check`: the generated files
  match their sources. `make check-docs`. `python3 scripts/cee-share.py --gate` against `wifi-iwm-join` and against main.
- x86-64, debug: `make test` with four CPUs (465 s), `test-smp2` (227 s), `test-smp1` (212 s), `test-chaos` (299 s),
  `test-harness-retry` (290 s), `test-crash` (209 s); the network harness passes in each. Release: build and
  `make test` (21 s).
- AArch64, debug: build, `make test` with four CPUs (355 s), `test-smp2` (248 s), `test-smp1` (222 s), `test-chaos`
  (354 s), `test-harness-retry` (380 s). Release: build and `make test` (28 s).
- `make BUILD=release test-net-login` on x86-64, as CI runs it, with OpenSSL 3.5 for its certificates: every stage
  passes but stage c, which fetches by a name on the internet and is skipped on a machine that resolves no outside
  names.
- `test-net-login` failed the first time it ran with this unit's checks: they were in stage g, and every command
  they run writes to the kernel's log, a ring of 32 KiB, which no longer held the line of the boot that the USB
  stick's stage looks for further on. The wifi commands themselves had passed. The checks are now a stage of their
  own, w, after the stick's, and the run above is with them there.
- `make analyze` on both architectures: no finding that the baseline for CI's compiler does not hold already. The
  gate itself stops here before comparing, because the baseline is reviewed for CI's compiler and not for this
  machine's clang 18.

Left to branch CI: the analysis gate with its own compiler, the reproducible build, and the acceptance tests that a
pull request runs.

## What has not been tried

A join that succeeds, anywhere but in the tests: QEMU has no Wi-Fi adapter, and the laptop's has run none of this
yet. The first `wifi join` on the laptop is also the first time the command, the layer, the driver and Intel's
firmware meet.

Not in this unit: a network that keeps its name to itself, moving to another kept network when the joined one stays
away, and more than a passphrase (802.1X, WPA3).
