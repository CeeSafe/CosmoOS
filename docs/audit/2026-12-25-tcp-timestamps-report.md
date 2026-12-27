# TCP timestamps

2026-12-25, branch `tcp-timestamps`, on `sound-mixer`. Backlog NET-8, in part: ECN, CUBIC and a sender's Nagle are left.

## Before and after

Before: a connection could not tell which of two sendings the peer had answered. A segment that came late counted as
lost, and halved the sender's window: with one in a hundred 3 ms late, a 100 Mbit/s way carried 16 Mbit/s. When the way
became longer than the retransmission timeout, nothing sent could be timed any more, since all of it was sent twice: in the
test, a transfer whose way grows from 10 ms to a second broke off. And with 4 MiB windows nothing kept a segment from
the sequence numbers' last time round from being taken for a new one.

After: both ends say the time in every segment, and the echo tells the sendings apart. The late segments cost nothing,
the longer way is measured at the first acknowledgement, and an old segment is dropped.

## Two faults on the way

- **A timeout's doublings were taken back by any progress**, also when nothing had been timed since. On a way longer than
  the timeout, that is with every acknowledgement: 202 timeouts for 2 MB where 3 are enough. They last now until a round
  trip has been measured (RFC 6298 5.7), whether the peer has timestamps or not.
- **A FIN acknowledged after a timeout** had gone back to before it was not seen as acknowledged. One byte too many left
  the send buffer, and the FIN went again with the number behind its own, which no peer acknowledges. Whether the FIN has
  been sent is now read from what has been sent (`finOut`).

And a segment that fills the last hole is acknowledged at once (RFC 5681 4.2). It waited 40 ms before, at the end of
each recovery.

`tools/tcp-again-probe.py` shows each of the three with the old code (`--old backoff`, `--old fin`, `--old hole`) and
none without.

## Decisions

- The clock counts milliseconds, as RFC 7323 has it (between a millisecond and a second). What is sent once is still timed
  to the nanosecond, by the old way.
- It starts at a hash of the two ends and the secret of the SYN cookies, not at a random number: a peer in TIME_WAIT lets
  the same two ports connect again when the new SYN's time is later.
- A segment without timestamps on a connection that has them is taken, as Linux takes it. RFC 7323 would have it dropped,
  but a middlebox that strips options in mid-flight would then end every connection.
- A SYN cookie agrees to no timestamps, as it agrees to no other option.
- No system setting turns them off.

## Validation

- `test_tcp`, `test_tcp_link` and `test_netparse`, and the fuzz target over TCP segments with timestamps in its inputs.
- Thirty faults put in on purpose, one at a time (what is echoed, what counts as old, what is undone and when): the tests
  notice each.
- Linux's own TCP at the other end, both ways, over a link of no delay, 40 ms, and with one frame in 1,000 and in 100
  lost: every byte arrives, with the three options agreed.
- Whole boots with four CPUs under QEMU: x86-64 206.0 s, ARM64 260.9 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- The analyser has nothing new to say on either architecture.
