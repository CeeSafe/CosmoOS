# Wi-Fi: joining a network

2026-12-29, branch `wifi-join`, on `wifi-iwm`.

The fourth unit of backlog DRV-48 (the owner's laptop, an MSI GE60 2PC with an Intel 3160). The half of Wi-Fi that is
the same for every chip can now join a network: an open one, or one with a passphrase (WPA2 with CCMP), and carry the
interface's frames over it. No driver joins yet: the Intel driver answers `join` with `-ENOTSUP` until its next unit,
so on the laptop this unit changes nothing that can be seen. It is written first because the driver's joining is
written against it, and because all of it can be tested without the chip.

## What is done

**A station** (`kernel-services/network/wlansta.cee`). One for each adapter: it authenticates, associates, agrees keys,
and then is the interface's link. A worker thread serves them: the frames that matter are queued for it from the
driver's interrupt, at most 32, and it does what time asks. It has the default priority and sleeps until it is woken while
no network is joined or wanted. A request without an answer is sent again after half a
second, three times. A network stays wanted after a try that failed for a reason that may pass, and is tried again
every ten seconds; a passphrase the access point does not take, or a handshake that does not confirm the beacon, ends
the wanting. An access point not heard for ten seconds is gone, and the interface loses its link.

**WPA2's arithmetic** (`kernel-services/network/wpa.cee`, over the groundwork's SHA-1 and AES). The pairwise keys from
the passphrase's key, the two addresses and the two numbers (IEEE 802.11-2020 12.7.1); the EAPOL-Key frame read,
checked, built, and its key data unwrapped (12.7.2; key descriptor version 2 and no other); CCMP for a data frame of
each header shape (12.5.3).

**The handshake's three rules** (invariant N38, docs/kernel-services/network/design.md, "The handshake"). A key in use
is never installed again: the first message, which nobody signs, makes only keys that wait, and a third message that
confirms the key already in use gets its answer and changes nothing, so no packet number is ever used twice ("Key
Reinstallation Attacks", 2017). The RSN element the beacon announced must be in the third message byte for byte, or
the station does not join. And once there are keys, no frame of the handshake is taken without them.

**Data.** Ethernet frames from the stack go out as 802.11 data frames to the access point, encrypted in the station
(software CCMP, so a driver is handed finished frames); frames in are decrypted, their check held, and only then their
packet number counted against the last of its traffic class or its group key. A network with keys hands the stack
nothing that was not encrypted.

**A driver's side** (`wlan_ops`). Four functions beside `scan`: `join` (tune to this access point), `assoc` (it took
the station, under this number), `leave`, and `tx` (a whole frame, already encrypted when it is to be). `iwm` has all
four as "not yet".

**`/dev/net/wlan`**. `join [wlanN] <name> [<passphrase>]`, both in hexadecimal, and `leave`. A write of `join` returns
when the network is joined or with what ended the try; the station's line in the state says `joined`, `joining` or
`down`, with the last errno and its counts. Among several access points of one name the strongest that can be joined
is chosen; a name that is not among those heard is scanned for first. A command may now be 256 bytes.

**Errnos.** `ENOKEY` and `EKEYREJECTED` were in `errno.h`; nothing was added.

## Tests

`tests/host/test_wlansta.c`, nine tests, links the layer, the station, the arithmetic and the buffers whole; the test
is the access point and the clock. One of them plays a station's life against `tests/host/wpa_vectors.py`, a model
written with Python's hashing and OpenSSL's AES and none of this tree's code: the two messages the station sends in
the handshake, its encrypted frames with their packet numbers, its answer when the group's key changes and when the
third message is repeated are the model's byte for byte, and it takes the model's frames once each. The others: an
open network frame by frame; requests without answers and refusals; a wrong passphrase in each of the three ways an
access point shows it; eleven handshake messages that are none, and a third message with another RSN element than the
beacon's; a network that goes silent, a farewell, and the new keys of the next joining; more frames than the station
holds, and an adapter unregistered with frames waiting, every buffer counted; a program that waits for `join`; and
every model frame cut at every length and with every byte changed while joined.

`tests/host/test_wpa.c`, six tests: the standard's vectors for the PRF and for CCMP, and the model's handshake and
frames.

`tests/host/test_wlan.c`, one test more: `join` and `leave` up to the station, with the key PBKDF2 makes of a
passphrase held against Python's.

`tests/fuzz/fuzz_wpa.c`: the handshake's and CCMP's decoders on what a fuzzer makes of the model's frames, with the
model's keys, so that it works behind the checks too.

## Tests that were tested

Twenty-three mistakes were planted, one at a time, each in a build of its own, and the three test programs run against
each. Twenty-one made a test fail:

- in the station: a key in use installed again when the third message repeats; the group's key installed again, with
  its counter; a recorded frame, and a recorded group frame, taken a second time; the beacon's RSN element not held
  against the third message's; the third message's check not checked; the handshake's frames taken unencrypted once
  there are keys; data taken unencrypted on a network with keys; the station's own broadcast handed to the stack; the
  stack's frames sent before the keys are agreed; a network that went silent not noticed; another network's frames
  taken for this one's; a wrong passphrase not noticed from the repeats; one packet number for every frame out; the
  farewell that follows a wrong passphrase taken as the access point's choice;
- in the ciphers: the two addresses not put in order for the keys; the retry bit, and the sequence number, under a
  frame's check;
- in the layer: the passphrase's key made with one round fewer; the strongest access point chosen though it cannot be
  joined; a passphrase of seven characters taken.

The seventh of these was not found at first. The tests sent no unencrypted handshake frame to a station that had its
keys; "what a handshake does not take" now forges one, and the mistake fails it.

Two changed nothing a test can see:

- The queue taking a thirty-third frame: the function refuses a full queue once before it copies the frame and once
  more, under the lock again, before it queues the copy, and the planted line is the second look. It is what keeps
  two senders from both taking the last place; a host test has one thread, so nothing comes between the two looks.
- The keys kept when a network is left: an idle station takes no frame and sends none, and the next try forgets
  everything before it begins. The line is there so that no key stays in memory after its network, which is not
  something a test of what the station does can show.

## After review

Four findings of the review on the pull request, all right, and two more places of a mistake it found in the unit
before this one. Fixed in a commit after the first two. Each was planted again, one at a time, in the fixed code, and
`test_review` in `tests/host/test_wlansta.c` found each (the last column).

| What | Before | Now | Planted again |
|---|---|---|---|
| A try finished as another | The worker handled an association response in steps, with the driver's `assoc` (which sleeps) in the middle, and committed the result whatever had happened meanwhile; a command's leave and join ran between its steps, and the driver could be told of one network while the state said another | A command's join or leave, and the worker's turn at one frame or at the timers, are one at a time (`TURN`, a mutex taken before the layer's `CALLS`). `wlan_sta_gone`, which runs under `CALLS`, cannot take it: every try has a number (`attempt`), and the worker looks after each call of the driver whether the try is still the adapter's | Without the look: a link comes up for an adapter that went. Without the turn in join: the driver's stand-in sees one mutex held where it expects two |
| Frames of an earlier try | A frame that waited in the queue while its network was left and another (or the same) joined was read as the new try's: a late authentication answer moved the new try on | Each queued frame carries its try's number and is dropped when that is no longer the adapter's | The stale answer sends an association request |
| A join for a network that hides its name | A join that waits scans when the network is not among those heard, but for any network; one that keeps its name out of its beacons answers only a request by name, so it was never found | The scan asks by name (`wlan_scan.ssid`, which the driver sends as a directed probe request) | The driver's stand-in is asked for no name |
| The driver not told to leave | When the driver's `join` failed, or went well and the first request could not be sent, the station was idle and the driver still on the network's channel; wlan.h says `leave` follows a `join` that failed, too | `begin()` calls `wlan_drv_leave` on both | The leaves are not counted |
| A time that could go backwards (twice) | `findBss` read the clock before the lock and subtracted a network's stamp; the worker's timers subtracted the last beacon's stamp, which the interrupt writes, from a clock read earlier. Either difference could be negative, which is a kernel panic | `findBss` reads the clock under the lock and uses `since()`; the timers compare before they subtract | `findBss`: the test panics in the checked subtraction. The timers: the first commit's `wlansta.cee` panics at that line under the same test |

Checked again after the fix: `make host-test`, `make cee-check`, the analyzer gate, and the debug boots of both
architectures.

## Validation

Run where this was written, a four-CPU x86-64 Linux machine without KVM, with clang 18.1.3 and QEMU 10.0.13 built from
its source (boots are emulated, and other builds ran beside some of them, so the times say nothing about the system):

- `make host-test`: every test passes. `make fuzz FUZZ_RUNS=50000`: no failure. `make cee-check`: the generated files
  match their sources. `make check-docs`. `python3 scripts/cee-share.py --gate` against `wifi-iwm` and against main.
- x86-64, debug: `make test` with four CPUs (415 s), `test-smp2` (219 s), `test-smp1` (206 s), `test-chaos` (324 s),
  `test-harness-retry` (302 s), `test-crash` (210 s); the network harness passes in each. Release: build and
  `make test` (21 s).
- AArch64, debug: build, `make test` with four CPUs (352 s), `test-smp2` (246 s), `test-smp1` (223 s), `test-chaos`
  (344 s), `test-harness-retry` (339 s). Release: build and `make test` (27 s).
- `make BUILD=release test-net-login` on x86-64, as CI runs it, with OpenSSL 3.5 for its certificates: every stage
  passes but stage c, which fetches by a name on the internet and is skipped on a machine that resolves no outside
  names.
- `make analyze` on both architectures: no finding that the baseline for CI's compiler does not hold already. The
  gate itself stops here before comparing, because the baseline is reviewed for CI's compiler and not for this
  machine's clang 18.

Left to branch CI: the analysis gate with its own compiler, the reproducible build, and the acceptance tests that a
pull request runs.

**After the first run on GitHub.** Two of CI's boots, one on each architecture, failed the kernel's `lockup-soft`
self-test: a second report of a stall where it expects one. The cause was this unit's. The station's worker had been
made with priority 0, which is the highest, where the default was meant, and it woke once a second with nothing to
do; where that fell on the test's CPU it ran before the test's spinning thread, which ended the stall the detector
was timing and began another. No boot here had met it. The worker now has the default priority, as the network's
other workers have, and sleeps until it is woken while no network is joined or wanted. The host test's stand-in for
`thread_create` had ignored the priority; it now holds it against the default, and "an open network" holds the
worker's sleep. Run again after the change: `make host-test`, `make cee-check`, the gate and `make check-docs`, and
`make test` on x86-64 (370 s) and on AArch64 (444 s), both debug; the other steps above ran before it.

## What could not be tested

No frame in these tests came from a real access point. The access point of `test_wlansta` is written from the same
standard as the station and by the same hand: the model checks the arithmetic independently, and not the order and
shape of the frames, which only a real access point can confirm. That waits for the driver's joining, on the owner's
laptop. Until then nothing calls this code on a running system except `join` written to `/dev/net/wlan`, which the
Intel driver refuses.

## Known limits

- Without protected management frames (802.11w) a forged deauthentication sends the station away, as on every WPA2
  network; it joins again. During a handshake, after the second message, a forged one reads as a wrong passphrase and
  ends the wanting until the next `join`.
- TKIP, WEP, WPA3 alone and 802.1X are not joined (the scanning unit lists and marks them).
- The station stays with the access point it joined: it does not move to a stronger one of the same name.
- The passphrase's key is kept in kernel memory while the network is wanted, for the next try.
- CCMP in software, about 40 Mb/s on one core (the groundwork's measure), is enough for the rates of the first driver.
