# What one socket call asks, and how long it waits (2026-12-23)

Backlog LX-8, and three defects found on the way to it.

## What was wrong

- `recv(MSG_PEEK)` on a TCP or UDP socket took the bytes. A server that looks
  at the first bytes of a connection to tell TLS from plain text lost them.
- `recv(MSG_DONTWAIT)` on one waited. `MSG_WAITALL` returned the first piece,
  and a cut datagram's `msg_flags` did not say `MSG_TRUNC`. Only unix sockets
  heard any of it.
- A receive into no room, `read(fd, buf, 0)`, spun in the kernel for as long
  as bytes waited on the connection: TCP's answer 0 meant "nothing yet", and
  the wait for more was over before it began. A kill did not end it.
- `recv(fd, NULL, 0, MSG_PEEK | MSG_TRUNC)`, which asks how long a message is
  before there is a buffer for it, was `EFAULT`, and so was any call with no bytes
  at address 0.
- `SO_RCVTIMEO` and `SO_SNDTIMEO` were refused. A program that does not look
  at `setsockopt`'s answer then waited for ever.

## What changed

- The socket layer takes a call's flags beside its bytes (`ksock_send`,
  `ksock_recv`), for sockets of every family, and both system-call doors pass
  them on. TCP and the datagram queues can be read without taking
  (`tcp_peek`, `mbufq_peek`).
- A time limit is read when a call starts and holds for the whole call. It
  covers `recv`, `send`, `accept` and `connect`, and `read` and `write`.
- `SO_LINGER` with seconds makes the last close wait for the peer's
  acknowledgement. `SO_BROADCAST` is needed to send to 255.255.255.255.
- Linux's `MSG_WAITALL`, a stream's `MSG_TRUNC`, `sendmmsg` (glibc's resolver
  asks two questions with one) and `recvmmsg` are in the Linux layer.
- The C library's `send`, `recv` and their longer forms pass `MSG_DONTWAIT`
  and `MSG_PEEK` on and refuse other flags; they dropped them all.
- `io_poll` is ported to CeeSafe.

## Decisions

- **The kernel's flag for a datagram's whole length is the caller's to ask.**
  The native `recvmsg` does not pass it: its result is what was copied, which
  its caller may use as a length.
- **A program's exit does not linger.** The reaper closes a dead program's
  handles, and a peer that has gone would hold it for the seconds named. A
  non-blocking socket's close does not wait either; Linux's does.
- **`MSG_PEEK` with `MSG_WAITALL` looks at what there is.** Linux waits for
  all. The loop would have to look again at bytes it has seen.
- **`recvmmsg`'s time limit is Linux's**, looked at after a message has come,
  so that a program written against it finds what it knows.

## Tests

- `lxmsg` (new, in every boot): six parts over TCP, UDP and unix sockets. It
  passes on Linux.
- `test_socket`: the flags and the limits against a clock of its own. Its
  digest was recorded again: with the early answer to an empty receive taken
  out, the old digest comes back.
- `test_tcp_link`: a look before every read of its transfers, compared with
  what the read gives. `test_mbuf`: a look at a packet of two clusters.
- `init`'s self-test: the C library's flags.
- `tools/lx-msg-flags-probe.py` puts the old answers back, and `lxmsg` fails.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 198.4 s, ARM64 247.0 s. `make host-test` passes.
- `make test-net-login` passes on x86-64, but for its one step that needs the internet, which this machine has not.
- `tools/lx-msg-flags-probe.py` and its `--old` pass on x86-64.
- `tools/poll-timer-probe.py` and its `--old` pass on x86-64.
- The analyser has nothing new to say on either architecture.

## Gaps

- LX-8 lists what `setsockopt` still refuses.
- TCP's urgent byte is not built: `MSG_OOB` is refused.
