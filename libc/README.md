# libc

The native C library (docs/libc/). Applications reach the kernel only
through it: `include/` holds the standard headers (`stdio.h`,
`stdlib.h`, `string.h`, `unistd.h`, `fcntl.h`, `dirent.h`, `spawn.h`,
`sys/wait.h`, `signal.h`, `sys/socket.h`, ...) plus `cosmo/` for the
native extras (`procinfo`, `klog_read`, `sysctl_get`) and the raw
system-call wrappers (`cosmo/syscall.h`, internal); `src/` holds
`crt0.S`, `errno` and the thread block behind it (`tcb.c`), strings, the
allocator, stdio and `printf`, the
system-call wrappers, directories, `spawnve`/`spawnvp`/`waitpid`/`kill`,
sockets with `inet_pton`/`inet_ntop`. `libc.mk` builds `libc.a` and
`crt0.o`; every program links against them. The allocator and stdio are
locked for threaded programs, and `errno` is per-thread: it lives in a
block behind the thread pointer that `SYS_set_tls` installs, one for the
first thread and one beside each created thread's stack
(`docs/libc/invariants.md` L8). No
`fork`. `<math.h>`, printf's `%f`, `%e`, `%g` and `%a`, and `strtod` are
CeeSafe, exact or within a hair of it, and the same on both processors
(`docs/libc/math.md`); there is no `long double`. Host tests:
`tests/host/test_libc.c` and `tests/host/test_math.c`.
