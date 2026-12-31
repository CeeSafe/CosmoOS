# The workers' barrier returned before a packet queued ahead of it

2026-12-31, branch `net-worker-order`. Backlog NET-43.

Before: `net_workers_barrier` queued an item on every receive worker and waited for it. A worker's turn is up to 64
packets and then every item. A packet that came while the worker was at its items, or that lay behind the 64, was queued
before the barrier and handled after it had returned.

After: the barrier's handler, which runs on the worker, first takes the packets that wait on that worker's queue
(`barrierDone`, `kernel-services/network/netif.cee`; N39).

## How it was found

`net-pf-clear` failed with one CPU: "translated to the guest", once in CI on main (`caddfc37`) and once in five local
boots of a branch that does not touch the network. In both, one packet was still queued when the interface went
(`pfcu unregistered (1 queued packets dropped)`). The test injects a packet, calls the barrier and looks for the result.

Read from the code, not traced in those boots: a worker that ends a wait from inside an item can be interrupted there
by the thread it woke, since a wake interrupts an equal (SMP-14, merged the day before). The test then queues its
packet and the barrier's item, and the worker goes on with its items: the barrier first. The first CI run of main with
SMP-14 is the first that failed so.

A first attempt to show it did not: with main's worker made to sleep between its packets and its items, `net-pf-clear`
passed, for the worker was idle when the packet came and took it at once.

Besides the tests, `netif_unregister` and the DHCP client's stop call the barrier. Both need the worker past what it had
begun and its items done, which held before.

## Tests

- `net-barrier-packets`, debug boots: an item holds a worker while 70 packets are queued for it, and the barrier must
  return with all 70 handled.
- `tools/net-barrier-packets-probe.py`, x86-64 with one processor: the boot passes, 70 of 70. With `--old` the handler
  takes no packets: 0 of 70, and that test alone fails (1 of 567).
- Pass: debug boots on x86-64 with one and four processors and on AArch64 with two; `test-chaos`; the release boot of
  x86-64; the host tests; `analyze` for both.
- Again on top of CFS-47's change: x86-64 with one and four processors, the host tests and `make fuzz` pass.
- Not run: the matrix's other targets.
