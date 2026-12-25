# Filters a Linux program puts on its own calls

2026-12-23, branch `linux-seccomp`. The filter of roadmap 2.0 SE2.

## Before and after

| | Before | After |
|---|---|---|
| `seccomp(2)`, `prctl(PR_SET_SECCOMP)` | `-ENOSYS`, `-EINVAL`: a sandbox does not start, or its program runs without one | Linux's filters, on each thread, with Linux's checks and answers |
| A call the filter refuses | went ahead | an error number, `SIGSYS` with the call in it, or the end of the thread or process |
| A Linux program's children, threads and next program | | have its filters |

## How it holds to Linux

The checker and the interpreter were compared with a Linux 6.18 kernel's own on
120,000 random programs, half of them valid: Linux took the 53,392 that this
kernel takes, refused the 62,733 that it refuses, and gave the same answer to
every call (the rest read the call's address, which the comparison could not
know). The comparison is not in the tree: it needs a Linux kernel to run on.
`lxseccomp` was written against that kernel first and passes on both.

## Where it differs

- No supervisor answers for a program (`SECCOMP_RET_USER_NOTIF`, backlog
  LX-39), and there is no tracer, so `SECCOMP_RET_TRACE` is `-ENOSYS`, as on
  Linux without one.
- Nothing asks for `no_new_privs` first: here no exec gains privileges.
- A filter's lines in the kernel's log stop after 32.
- A filtered thread cannot run a native CosmoOS program.

## What it costs

A thread without filters pays one load and one branch a call. With filters,
each instruction of each is interpreted; nothing is compiled.

## Tests

- Whole boots with four CPUs under QEMU: x86-64 194.8 s, ARM64 240.6 s. `make host-test` passes.
- The analyser has nothing new to say on either architecture. The fuzz targets run 50,000 mutations each.
