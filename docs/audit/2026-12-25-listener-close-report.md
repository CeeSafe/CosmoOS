# A listener's port is free when it is closed

2026-12-25, branch `listener-close`. Backlog NET-38.

## Before and after

Before: a program closed its listening socket, bound a new one to the same port
and was told now and then that the port is in use. A server that starts again at
once does just this. A local boot found it in `lxmsg`, one of some ten that day.

After: when `close` returns, the port is free. The same goes for a UDP socket,
and a connection's last bytes leave with the close.

## The fault

A worker that has queued a connection wakes the listener's socket after it has
dropped the connection's lock. It held a reference to the socket till then. The
woken program could accept, and close the listener, before the worker let go: the
program's reference was then not the last, so the close was left to the worker.
For as long as the worker had not run again, the port was taken.

The same reference had misled the self-tests' count of sockets before
(`net-accept-race`, 2026-10): that was settled in the tests, which wait for it.

## How it is done

`sock_wake_ref` counts the wake in the socket, apart from the object's
references. It is taken under the lock under which a release detaches the socket
from its pcb, so a socket that is found there is not gone. The release does all of
the close and leaves only the memory, which goes with the last wake.

A raw socket's wake is a whole reference, as before: its delivery puts the packet
into the pcb after the lock is dropped, and it has no port to free.

## Tests

- `test_socket` ("socket late wake"): with none, one and two wakes still under way,
  for TCP and UDP, the last reference closes the pcb before it returns; the memory
  and the count of sockets go with the last wake; a raw socket stays whole.
- `lxmsg`, on the running system: a closed listener's port is bound again at once.
- `tools/listener-close-probe.py`: each worker lets go 20 ms late. `lxmsg` passes;
  with `--old` its bind is refused.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 210.6 s, ARM64 229.8 s. `make host-test` passes.
- The guide's pages pass against the release image on x86-64.
- The analyser has nothing new to say on either architecture.
