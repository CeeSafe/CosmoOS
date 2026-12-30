# Wi-Fi: the Intel 3160's driver joins

2026-12-29, branch `wifi-iwm-join`, on `wifi-join`.

The fifth unit of backlog DRV-48. The Wi-Fi layer could join a network (`wifi-join`) and the Intel driver could scan
(`wifi-iwm`); the driver answered `join` with `-ENOTSUP`.

## Before and after

| | Before | After |
|---|---|---|
| `join` on the laptop's adapter | `-ENOTSUP` | the chip is tuned to the network, the layer authenticates, associates and agrees keys through it, and `wlan0` carries the stack's frames |
| Rates | none | 802.11a/b/g's, 1 to 54 Mb/s |

"After" is what the tests here show against a simulated chip. **No real adapter has run this driver yet**, its scanning
included: the laptop is on the owner's network and was not reachable from where this was written.

## How it is done

All of it is in `drivers/network/iwm.cee` ([the driver](../../drivers/network/README.md)), and all of it follows
OpenBSD's `iwm(4)` as the scanning part does; each sequence names its function.

**Joining** is `iwm_auth`: the radio's first context is moved to the network's channel; this station's context is
added, with the rates an acknowledgement may come at (`iwm_ack_rates`) and 802.11's own contention parameters; the two
are bound; the access point is added as the firmware's station 0, with the four queues the start set up; the table of
rates is sent; and the firmware is asked for two beacons' time on the channel (`iwm_protect_session`), in which the
layer authenticates and associates. From the return on the driver takes frames.

**Associated** is `iwm_run`. The firmware wants to know when the access point's next DTIM is, by the chip's clock and
by the access point's. OpenBSD has that from its 802.11 stack; here the driver reads the joined network's beacons
itself (the timestamp, the TIM element, the chip's clock from the radio's report) and waits for one, five beacons'
time at most, when the layer says the access point took the station. Then: the station again, the association, the
smart FIFO's setting for one, every group's frames allowed, the power commands (no power saving), all of the radio's
time, and the rates.

**Frames out** are `iwm_tx`, through the first of the firmware's four data queues. Each place of the queue has 2 KiB
of DMA memory of its own, into which the frame is copied behind its transmit command, so nothing is mapped per frame
and nothing is allocated when a frame is sent. The station's own frames name their rate, the network's lowest basic
one. Data goes by the firmware's table.

**Rates.** OpenBSD begins at the lowest rate and lets its rate control climb. This unit has no rate control: the table
begins where the strength of the access point's last beacon suggests (54 Mb/s above -62 dBm, down to 6 below -84) and
goes down through the access point's rates to the lowest basic one, and the firmware takes the next entry with every
retry of a frame. That is a start, not an answer: on a link whose strength does not tell its quality, frames will go
out at too high a rate and be retried more than they should be.

**No key in the chip.** OpenBSD gives the firmware the pairwise key and lets it do CCMP. Here the layer does it
(`wpa.cee`), for one reason: the handshake, the replay check and the cipher are tested against an independent model
there, and a second path through the chip would be one more thing nobody has seen work. `aes.cee` does about 40 Mb/s
on one core, which is the ceiling until the chip does it.

**Frames in** go up as they came, management and data, with a good checksum; the layer sorts them.

**Leaving** is `iwm_run_stop` and `iwm_deauth`: what the station still had to say is waited for, a third of a second
at most; then the association, the time asked for (if it did not end by itself), what is still in the chip (flushed,
and each frame's report waited for), the station, the binding and the station's context are taken back, and the radio
goes back to where a scan left it.

**When a step fails.** A join fails where OpenBSD's fails: on the two answers it reads (the binding's and the
station's), and on a command that is not answered. A mark of failure on an answer OpenBSD does not read is a line in
the log, and the two commands it does not wait for (the rates, the smart FIFO's setting) are gone on from without
their answer. What a failed join had told the firmware is taken back. A firmware that does not follow a leave is
stopped, and the next scan or join starts the chip again; OpenBSD restarts it at once.

**The firmware file** is refused when its flags say it expects another kind of join: a longer binding, another
layout of the radio's time among networks, or sharing that time out by itself.

Where this differs from OpenBSD's driver, on purpose:

- the table of rates is sent after the station is added, not before (OpenBSD sends it first and does not wait for
  the answer);
- no rate control, and no key in the chip, as above;
- OpenBSD marks a data frame for protection (RTS/CTS) when the network asks for it or the frame is long; this unit
  never does;
- before a leave, frames on their way are given a third of a second, so that the layer's farewell goes out;
- a firmware that does not follow a leave is stopped until the next use, not restarted at once.

## How it was checked

- **The numbers.** The 159 constants this unit adds (command numbers, flags, every offset and size of the eleven
  commands) were printed by a program compiled against OpenBSD's `if_iwmreg.h`, as before.
- **Intel's file.** `test_iwm` passes with `iwlwifi-3160-17.ucode` in place of the made file: its flags pass the new
  refusals, and the scheduler's table is counted the way that file's flags say.
- **Reading twice.** The sequences were first written down from `if_iwm.c` with their offsets and the line each comes
  from, and the driver was written from that. `iwm_tx`, `iwm_rx_tx_cmd`, `iwm_run`, `iwm_add_sta_cmd`,
  `iwm_ack_rates`, `iwm_mac_ctxt_cmd` and every place where OpenBSD varies by what the firmware says of itself were
  then held against the source again. That second reading is where the rule above came from: the driver's first
  version failed a join on any answer marked as failed, which is stricter than the driver that is known to work.
- **Faults put in.** See below.

What is not independent is the same as before: the simulated chip checks each command against what the test's author
read in `if_iwm.c`. The real firmware's answer is the laptop's to give.

## Tests

`tests/host/test_iwm.c`, fifteen tests (four new), in `make host-test` under the sanitizers. The simulated chip now
knows the eleven commands of a network, each only in the order and with the contents the firmware's interface
describes, and the data queue: it reads a frame back out of its descriptor's buffers, checks the transmit command
(flags, rate, retries, the scratch pointer, the scheduler's count for the place and its copy) and reports the frame
done, late, failed, or not at all.

- a network joined, used and left: each command in order; the station's context before and after the association,
  with the DTIM's time worked out from a beacon; the station's own frames and data, with and without a QoS field;
  frames in; a scan while joined; the time event's end; the leave; and the same again;
- joins that are refused (beacons too close, no rate in common, during a scan), an association with no beacon, with a
  beacon that has no DTIM and with another network's, the 5 GHz band, a weak signal's rates, and a join over a join;
- the queue: 224 frames held and the next refused, twice round the ring, a report that covers two frames, a frame
  given up, a leave with frames in the chip, frames that are none, and removal with frames in the chip;
- a step that fails: each command of a join, an association and a leave unanswered, the binding and the station
  refused, a flush that leaves a frame, where the driver goes on as OpenBSD does, and the chip dying while joined and
  while the layer waits for a beacon;
- four more files that are refused.

## Tests that were tested

Thirty-one mistakes were planted in the driver, one at a time, each in a build of its own, and `test_iwm` run against
each. Thirty made it fail as they stood:

- frames out: a report that covers two frames freeing one place; a place the firmware is through with left unmarked
  in the scheduler's table; one frame more taken than the ring's mark; a padded header not said to be padded; an
  acknowledgement expected of a frame to everyone; the station's own frames sent by the table of data rates; the
  scheduler's second copy of a frame's count not written; a frame longer than the longest taken; the frame's length
  in the command one short; the write pointer not moved after a frame; frames taken after the chip left the network;
- frames in: data not handed up;
- joining: any network's beacon taken for the joined one's; the association told without waiting for a beacon; the
  next DTIM's time without the beacons until it; beacons closer than the firmware survives taken; 802.11b's rates
  kept on the high band; 6 Mb/s not among the rates of an acknowledgement; the rates table begun above what a weak
  signal carries; a join while a scan runs; the association without the station's queues told again; the binding's answer not
  read; a binding marked as failed gone on from; the rates' answer waited for, and a join failed without it; another's
  time event ending this one;
- leaving: the time to join in not given back; frames in the chip not flushed before the station goes; the station
  removed while it is still drained; leaving without waiting for the frames on their way;
- a scan while joined that stays away as long as it likes.

One was not found at first: the joined network remembered across a stop of the chip. The test of a chip that dies
while joined had the layer say "leave" before the next join, which forgets the network by another way. "A step of a
join that fails" now also scans, and joins, straight after such a death: the simulated chip refuses a joined
station's scan and anything taken back that the new firmware was never told, and the mistake fails it.

## After review

Two findings of the review on the pull request, both right and one serious, fixed in commits after the first; and
what the review found in the units below, carried into what this unit added to the driver.

- **A beacon could stop the kernel.** When the station is associated the firmware is told when the access point's
  next DTIM is: `count * interval * 1024` microseconds from the last beacon, added to the chip's stamp and to the
  access point's clock. The count is a beacon's byte and the clock a beacon's eight; the product does not fit 32 bits
  for a long interval (255 beacons of 65535 time units), and the clock can be near its end. CeeSafe's arithmetic is
  checked, so either was an overflow, which in the kernel is a panic, and a beacon is anybody's to send. The sums now
  wrap, as iwm(4)'s do in C: nonsense in a beacon gets the firmware told nonsense about when to wake. Test:
  `test_beacon_extremes` joins a network with the longest interval and hears a beacon with the highest count and
  period and a clock about to wrap; the association goes through and the firmware is told the wrapped values. On the
  first commit's driver the test ends in the checked multiplication's panic. (The simulated chip refused the time
  asked for that join, because it compared the duration with four times the delay and the interval is odd; it now
  compares the delay with a quarter of the duration.)
- **The retry rates went up again.** A second finding, marked optional and right. The table of rates the firmware
  retries a frame through was filled by walking down iwm_rates' places, as iwm(4) fills it. The four CCK rates have
  their places before the OFDM ones, so on a network with both the walk went 12, 9, 6, then 11 and 5.5 Mb/s: after
  failing at 6 the firmware tried 11. The table is now filled down by speed (12, 11, 9, 6, 5.5), from the first rate
  to the lowest basic one. This is one place where the driver does not do as iwm(4) does. Test: the table told for
  the low band's network in `test_join`, and the simulated chip refuses any table with a faster rate after a slower
  one, which the walk by place produces.
- **From the units below:** the data queue's doorbell is written after `dma_sync_for_device` on the frame's memory,
  its descriptor and its count, as the command queue's is, and the simulated chip refuses a frame handed over without
  it; `ensureStarted` tells the layer the adapter's address until it is taken; a stop that finds the chip powered down
  answers from the stop that last looked at the DMA channels.

Checked again after the fix: `make host-test`, `make cee-check`, the analyzer gate, and the debug boots of both
architectures.

## Validation

Run where this was written, a four-CPU x86-64 Linux machine without KVM, with clang 18.1.3 and QEMU 10.0.13 built from
its source (boots are emulated, and other builds ran beside some of them, so the times say nothing about the system):

- `make host-test`: every test passes. `make fuzz FUZZ_RUNS=50000`: no failure. `make cee-check`: the generated files
  match their sources. `make check-docs`. `python3 scripts/cee-share.py --gate` against `wifi-join` and against main.
- x86-64, debug: `make test` with four CPUs (449 s), `test-smp2` (230 s), `test-smp1` (206 s), `test-chaos` (290 s),
  `test-harness-retry` (283 s), `test-crash` (222 s); the network harness passes in each. Release: build and
  `make test` (21 s).
- AArch64, debug: build, `make test` with four CPUs (344 s), `test-smp2` (260 s), `test-smp1` (227 s), `test-chaos`
  (362 s), `test-harness-retry` (364 s). Release: build and `make test` (26 s).
- `make BUILD=release test-net-login` on x86-64, as CI runs it, with OpenSSL 3.5 for its certificates: every stage
  passes but stage c, which fetches by a name on the internet and is skipped on a machine that resolves no outside
  names.
- `make analyze` on both architectures: no finding that the baseline for CI's compiler does not hold already. The
  gate itself stops here before comparing, because the baseline is reviewed for CI's compiler and not for this
  machine's clang 18.

Left to branch CI: the analysis gate with its own compiler, the reproducible build, and the acceptance tests that a
pull request runs.

## What has not been tried

**The adapter itself**, as for the scanning part, and more of it rests on the firmware here: whether version 17
takes each of the eleven commands as written, how long it takes to tune, whether two beacons' time is enough for an
access point that answers slowly, what it reports of a frame it gave up, and whether its scheduler's count of frames
done is the queue's place, as OpenBSD's code takes it to be. The first join on the laptop needs the build with this
module, Intel's file at `/lib/firmware/iwm-3160-17`, an access point whose passphrase the owner types, and the
kernel's log.

**Speed and range.** With no rate control and the cipher on one core, how fast and how far this goes is not known.

Not in this unit: rate control, 802.11n's and 802.11ac's rates, power saving, the firmware's own CCMP, protection
(RTS/CTS), roaming, and `wifi join` with a kept configuration, which is the next unit.
