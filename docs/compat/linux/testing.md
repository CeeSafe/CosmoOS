# Linux compatibility: testing

Constitution section 57 (every subsystem tested where it runs) and
section 61 (an ABI is tested with fixtures: layouts and numbers, good
and bad). The personality is tested at three levels: the pure
conversions on the host under the sanitizers, freestanding programs
that speak the raw Linux ABI on the target, and a real statically
linked musl program built by a Linux toolchain.

| Level | What | How to run |
|---|---|---|
| Host, conversions | `tests/host/test_linux.c` over `compat/linux/lxconv.cee` under ASan/UBSan: direct checks; a digest over 100,000 seeded inputs through every decoder (`0x3a72da1935783ee6`, the C's before SA5 replaced it; `LINUX_DUMP=1`, `LINUX_BENCH=1`); and one over 100,000 more through the encoders, stat, statx and termios out, every output byte (`0x7159817551c8dcff` with AArch64's `struct stat`, `0x15ff4a3eb99bf16f` with x86-64's: the C's before SA8 replaced it; the second layout by building the test for x86_64, under Rosetta on an arm64 Mac) | `make host-test` |
| Kernel self-test | `linux-elf` (`kernel/process/proctest.c`): the loader's note and program-header detection | `make test` (self-test builds) |
| Target, raw ABI | `/boot/tests/linux/lxhello`, `/boot/tests/linux/lxtest` from `/etc/rc.test` | `make test` |
| Target, real libc | `/boot/tests/linux/hello_musl` from `/etc/rc.test`, built when `musl-gcc` exists or `MUSL_GCC` is set | `make test` (CI always; locally see below) |
| Serial-log markers | `LINUXTEST_MARKERS`, `MUSL_MARKER` in `tests/boot/run_boot_test.py` | `make test` |

## `test_linux` (host)

Layouts: `sizeof(struct lx_stat) == 144`, `lx_utsname` 390,
`lx_sockaddr_in` 16, `lx_sockaddr_in6` 28, `lx_sigaction` 32. Open
flags: `O_RDONLY`; `O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC` (the last
dropped); `O_RDWR|O_APPEND|O_EXCL|O_DIRECTORY|O_NONBLOCK`; access mode 3
and an unknown bit refused. Stat: a directory with inode, mode 0755,
nlink, uid, gid, 4096 bytes (`st_blocks` 8, `st_blksize` 4096), times
split into seconds and nanoseconds; each `COSMO_DT_*` type to its
`S_IF*` bits. Wait status: exit 0, 7, 255; killed by 9 and 15; the
fault status 139 → `SIGSEGV`. Sockaddr in: an `AF_INET` address with
port 8080 (network order) and 127.0.0.1; too short (8 and 1 bytes)
`-EINVAL`; an `AF_INET6` address with `::1`; `AF_UNIX` is a family since
the unix-sockets unit (its rows are below).
Sockaddr out: a full 16-byte write with a canary after it; a 4-byte
buffer receives only 4 bytes but the call reports 16; an `AF_INET6`
address reports 28. Dirents: two native records (`hello`, regular,
`reclen` 24; `.`, directory, `reclen` 16) laid out with the name at byte
12 convert to two `linux_dirent64` records of 32 and 24 bytes with
`d_type` 8 and 4, NUL-terminated names and `d_reclen` set; a 40-byte
output buffer takes only the first; a record whose `reclen` is below
the header converts to nothing; `lx_dirent_type` for every native type
and an unknown one. Prot: `READ|WRITE`; an unknown bit refused.

## Kernel self-test `linux-elf`

`elf_validate` on the boot archive's `init`: succeeds, `cosmo_note` is
true, `phdr_vaddr` non-zero, `phnum > 0`, `phent == 56`. On
`tests/linux/lxhello`: succeeds, `cosmo_note` false, `phdr_vaddr ==
0x400040` (the program header table right after the 64-byte ELF header
in the text segment `user.ld` now builds with `FILEHDR PHDRS`). One of
the 62 self-tests.

## The target programs (`tests/linux/`)

Built by `tests/linux/linux.mk` for both architectures (milestone 10)
with the user compiler flags and `userland/user.ld` but **without**
`crt0.o` or `libc.a`, so they carry no CosmoOS note; `lxabi.h` supplies
`_start` (reads `argc`/`argv` from the initial stack, calls `main`,
`exit_group`s), raw `syscall`/`svc` wrappers `sc0..sc6` with the Linux
register convention, and `lx_clone` (a thread with `fn(arg)` on its own
stack, `exit` at the end). Numbers and
layouts come from `compat/linux/linux_abi.h`, the same header the
kernel side compiles, so a mismatch between the two sides is impossible
by construction (a wrong layout would be wrong on both sides and the
real-libc test would catch it). The archive carries them under
`tests/linux/` (`ramfs` gives `tests/` entries mode 0755) and the shell
runs them as `/boot/tests/linux/<name>`.

`lxhello`: `write(1, "hello from linux abi\n")`, exit 0.

`lxtest`: prints `LINUXTEST: PASS` or one `LINUXTEST: FAIL <check>
(<value>)` line per failed check and `LINUXTEST: FAIL (n checks)`. In
order:

| Area | Checks |
|---|---|
| identity, uname, time | `getpid` > 0, `gettid == getpid`, `getppid` > 0, uid/euid 0; `uname` gives `Linux`/`LX_MACHINE`; `clock_gettime(MONOTONIC)` advances across a 5 ms `nanosleep`; clock 99 `-EINVAL`; milestone 10: `CLOCK_REALTIME` is between 2020 and 2096, `time()` and `gettimeofday()` agree with it within 2 s, `REALTIME_COARSE` is not behind it, `BOOTTIME` is small |
| thread pointer | x86-64: `arch_prctl(ARCH_SET_FS, tcb)`, `%fs:0` reads the word, `ARCH_GET_FS` returns the base, `ARCH_SET_GS` `-EINVAL`; AArch64: `msr tpidr_el0`; both: a sleep, then the pointer again |
| brk, mmap | `brk(0)`, grow 8 KiB and write both pages, shrink back, a request below the start returns the old break; anonymous `mmap` of 8 KiB written, `mprotect` to read-only, `munmap`; a file mapping `-ENODEV`; RWX `-EINVAL`; `MAP_FIXED` at a free page, `MAP_FIXED` again on it replaces (reads 0), then `munmap`. Milestone 5: eight pages, `mprotect` of the middle two to read-only (page 0 still writable, the two readable with contents), to `PROT_NONE` (`write` from it `-EFAULT`), back to RW (the byte survived); `munmap` of one page, `mprotect` across the hole `-ENOMEM`, `munmap` of the whole range 0; `brk` grow, shrink to one page, regrow larger: kept page, zero page, new byte |
| files | `openat(AT_FDCWD, "/tmp/lxtest.txt", O_WRONLY|O_CREAT|O_TRUNC, 0644)`, `write`, `writev` of two iovecs, `fstat` (`S_IFREG`, size 22), reopen `O_RDONLY`, `pread64` at 6, `lseek` 0, `readv` into two buffers, `read` at EOF returns 0, `close`, second `close` `-EBADF`; `writev` of the same two iovecs to an `AF_UNIX` `SOCK_DGRAM` socketpair arrives as one 12-byte datagram (`writev` is one write; `tools/writev-probe.py`); `newfstatat` size, `stat` of a missing path `-ENOENT`, `/tmp` is `S_IFDIR`, fd 0 is `S_IFCHR`, `ioctl(1, TCGETS)` reports a canonical terminal with echo, `ioctl(1, TIOCGWINSZ)`, `TCGETS` on a plain file `-ENOTTY` and on an opened `/dev/console` 0, `access`; `mkdirat`, `rename` into the directory, `getdents64` sees `.`, `..` and `moved` (`d_type` 8) with 8-aligned records of at least 24 bytes, a second `getdents64` returns 0; `unlinkat`, `unlinkat(AT_REMOVEDIR)`; `chdir("/tmp")`, `getcwd` returns 5 (NUL included) and `/tmp`; `chdir("/")`; `umask` 022 |
| pipes, dup, fcntl | `pipe2(O_CLOEXEC)`, write 3 bytes, read them back; `dup`, `dup3` to 40, `dup3(fd, fd)` `-EINVAL`; `F_GETFL` on the write end is `O_WRONLY`; `F_DUPFD` from 50 lands at or above 50; `pipe2(O_NONBLOCK)`: an empty read is `-EAGAIN`, `F_GETFL` shows `O_NONBLOCK`, `F_SETFL(0)` clears it, `F_SETFL(O_NONBLOCK)` on the write end and 4096-byte writes fill exactly 16384 bytes before `-EAGAIN`; close every write end, `read(40)` returns 0 (EOF); `fstat(40)` is `S_IFIFO` |
| named pipes | (the named-pipes unit) `mknodat(AT_FDCWD, path, S_IFIFO\|0644)` 0, `S_IFCHR` 1:5 reads zeros and 0:0 opens as `-6` (`ENXIO`), `S_IFBLK` `-1` (`EPERM`), `S_IFSOCK` `-22`, the legacy `mknod` of the same path `-17` (x86-64); `openat(O_WRONLY\|O_NONBLOCK)` `-6` with no reader; a non-blocking reader then a non-blocking writer; `read` `-11` while empty; 4 bytes across; `fstat` `S_IFIFO`; `F_GETFL` shows `O_NONBLOCK`, `F_SETFL(0)` clears it, `F_SETFL(O_NONBLOCK)` and `read` `-11` again; the writer closed: `read` 0; `unlinkat` |
| rlimits | `getrlimit(NOFILE)` 1,024 and a maximum of that or more, `prlimit64(0, AS)` infinity, `RLIMIT_STACK` infinity; `setrlimit(NOFILE, 8)` then opens until `-EMFILE`; back (root); up to the maximum and a descriptor of 1,500; a maximum of 65,537 `-EPERM`; `cur > max` `-EINVAL`; another pid `-EPERM`; `setrlimit(STACK)` accepted and ignored |
| file mmap (milestone 10; the file-regions unit) | no mapping type, or a type past `MAP_SHARED_VALIDATE`, is `-EINVAL` (anonymous too) and type 3 is shared; a 6000-byte file mapped `PROT_READ` over 8 KiB matches and its tail is zero; a `PROT_READ\|PROT_WRITE` mapping at offset one page matches and a write to it leaves the file unchanged (`pread64`: copy-on-write); `MAP_SHARED\|PROT_WRITE` succeeds -- a byte written through it is read by `pread64` at once, a `pwrite64` is seen in it at once, `msync(MS_SYNC)` 0, `MS_SYNC\|MS_ASYNC` and an undefined bit `-EINVAL` (this used to assert `-EOPNOTSUPP`); a read-only `MAP_SHARED` sees a later `pwrite64`; a read-only fd: `MAP_SHARED\|PROT_WRITE` `-EACCES`, and `mprotect(PROT_WRITE)` of its shared mapping `-EACCES`; an unaligned offset `-EINVAL`; a bad fd `-EBADF` |
| signals, wait, kill (milestone 10) | `rt_sigaction` stores and reads back, refuses `SIGKILL`, signals 0 and 64 and a wrong `sigsetsize`; `rt_sigprocmask` block and read back; `wait4(-1)` `-ECHILD`; `kill(999999, 15)` `-ESRCH`; `kill(self, 0)` 0; signal 65 `-EINVAL`; `SIGCHLD` to self is dropped; `execve` `-ENOSYS`; then the handler tests: `kill(self, SIGUSR1)` runs the handler once with `SI_USER` and the sender's pid, the signal blocked inside, the mask restored after, `uc_stack` `SS_DISABLE`, the FXSAVE image present with the default MXCSR (x86-64) or the `esr_context` present (AArch64); `tgkill` gives `SI_TKILL`, an unknown tid `-ESRCH`; a blocked `SIGUSR1` stays pending (`rt_sigpending`) and is delivered by the unblock; `rt_sigsuspend` with a mask that admits it returns `-EINTR` after the handler and the old mask is back; `SA_RESETHAND` leaves `SIG_DFL`; `sigaltstack` 16 KiB accepted, 100 bytes `-ENOMEM`, an `SA_ONSTACK` handler runs on it (`sp` inside, `sigaltstack` from inside reports `SS_ONSTACK`), the query afterwards reports 0, `SS_DISABLE` round-trips; a store to `0x7000` with a `SIGSEGV` handler reports `SEGV_MAPERR` and the address and the handler steps over the instruction; the trampoline page reads back as its two instructions and a store to it is `SEGV_ACCERR`; `xmm0` survives a handler that zeroes it (x86-64) |
| fork (roadmap M3) | a `clone(SIGCHLD\|PARENT_SETTID\|CHILD_SETTID)` child: its own pid, `getppid` the parent, `gettid` the pid, the child-tid word written in its copy and not the parent's, the parent's tid word the pid; private anonymous memory (two pages), a shared anonymous page, a SysV shm attach and a global carried over; dispositions and mask inherited, a blocked pending signal not; its writes to private memory unseen by the parent and the parent's write after the fork unseen by it, its writes to shared and shm memory seen; an inherited pipe both ways; its own `shmdt` (`shm_nattch` 2 while it lives, 1 after); exit 42 reaped as `42 << 8`; `wait4(WNOHANG)` 0 while a child runs; a callee-saved FP register (`d8` / `xmm8`) set before the call is the child's after it; vfork through `clone(CLONE_VM\|CLONE_VFORK)` on a new stack: the child's write is the parent's memory and the parent returns only after the child's exit; x86-64 `fork`; `-EINVAL` for `CLONE_VM` alone, exit signal 0, `CLONE_FS`; `wait4(-1)` `-ECHILD` at the end |
| what BusyBox needed (roadmap M3) | a `nanosleep` of 5 s interrupted by a handled `SIGUSR1` from a child after 200 ms returns `-EINTR` with 3-5 s in `rem`; a child's 1 s `nanosleep` (no `rem`) and relative `clock_nanosleep` (with one), stopped 200 ms in and continued 400 ms later, end at 1 s or the continue, within 400 ms, not a whole second after it (LX-3), and `restart_syscall` with nothing recorded is `-EINTR`; `mkdir` of `/tmp/.` and `/tmp/./` is `-EEXIST`; `umask(027)` returns 022, a file created 0666 is 0640, a fork child's `umask` is 027; `fchmodat` 0604 reads back; `utimensat` with `UTIME_OMIT` and 2020-01-02 03:04:00 reads back, with no times is the VFS's now (not before a file made just before it), with `tv_nsec` 10^9 `-EINVAL`; `O_DIRECTORY` by Linux's literal number opens `/tmp` and is `-ENOTDIR` on a file |
| execve (roadmap M3) | refused with the caller intact: a missing file `-ENOENT`, no x bit `-EACCES`, text without `#!` `-ENOEXEC`, `#!` with no interpreter `-ENOEXEC`, a script naming itself `-ELOOP`; a forked child execs `lxtest exec-child` with two environment strings: the new image sees exactly them, its tid is its pid, the handle without close-on-exec is open and writable, the `dup3(O_CLOEXEC)` and `F_SETFD` ones are `-EBADF`, a caught signal is `SIG_DFL` and an ignored one `SIG_IGN`, the mask is kept, the thread pointer is 0 (x86-64); a `#!` script runs its interpreter with the line's one argument, the script's path and `a1`; an exec from a second thread ends the first and the new image's tid is the pid; a vfork child's exec lets the caller run before the child exits (the new image waits for the caller's byte, three seconds at most) |
| threads (milestone 10) | `clone` with the pthread flag set: the tid is at least `0x10000`, `PARENT_SETTID` wrote it, the child's `gettid` matches, its TLS is the `CLONE_SETTLS` value, the parent's TLS is untouched, the join through `CHILD_CLEARTID` completes, `tgkill(tid, 0)` afterwards is `-ESRCH`; `CLONE_VM\|CLONE_THREAD` alone `-EINVAL`, `PARENT_SETTID` to NULL `-EFAULT`, `CLONE_PTRACE` `-EINVAL`; x86-64: a `tls` that is no address `-EPERM`, for a thread and for a fork; a reader thread blocked in `read` gets `SIGUSR1` by `tgkill`: `-EINTR` and the handler ran in that thread; with `SA_RESTART` the read survives the signal and completes with data written later; two waiters on futex A (`WAIT_BITSET`, absolute `CLOCK_REALTIME` deadline) are moved by `CMP_REQUEUE` (2; a wrong value `-EAGAIN`), a wake on A finds nobody, `WAKE_BITSET` on B releases both; a past absolute deadline `-ETIMEDOUT`; a real bitset `-ENOSYS`; `sched_getaffinity` returns 8 with CPU 0 set, 4 bytes `-EINVAL`, an unknown pid `-ESRCH`; `sched_setaffinity` 0 / `-EINVAL` |
| poll, ppoll (milestone 10) | a pipe: the read end not ready, the write end `POLLOUT`; fd 77 `POLLNVAL` counted at once; a negative fd ignored; a 20 ms timeout with nothing ready returns 0 after at least 15 ms; a thread writing after 30 ms wakes a `poll(-1)` with `POLLIN`; `ppoll` with a zero timespec returns 0; 2000 entries `-EINVAL`; `ppoll` with a mask admitting a pending `SIGUSR1` runs the handler and returns `-EINTR` with the old mask back; `ppoll` with a mask and no signal returns 0 with the old mask back too (LX-31); the writer closed: `POLLHUP\|POLLIN` |
| select, pselect6 | (the device-readiness unit) a pipe pair: `pselect6` with a zero timeout returns 1, the write end's bit set, the read end's and the except set's clear; `nfds` 1025 `-EINVAL`; a closed fd's bit `-EBADF`, and the same bit above `nfds` not looked at (0); a pipe's write end with its reader gone is not in the except set (0) and is in the writable set (1); a 20 ms timeout with nothing ready returns 0 after at least 15 ms; a byte written: readable; a mask admitting a pending `SIGUSR1` runs the handler, `-EINTR`, the old mask back; `select` (x86-64) with a timeval, a timeval with `tv_usec` past a second `-EINVAL`; the writer closed: readable; **a `select` over `/dev/net/tap` and a UDP socket**: neither ready, eight ARP requests written, the tap's bit alone set within 2 s and the reply read; the bench `LINUXBENCH: pselect6 … ppoll …` |
| futex | `FUTEX_WAIT\|PRIVATE` with the wrong value `-EAGAIN`; `FUTEX_WAIT` with a 20 ms timeout `-ETIMEDOUT`; `FUTEX_WAKE` returns 0; operation 99 `-ENOSYS`; a misaligned word is `-EINVAL` on the past-deadline `WAIT_BITSET` path and on `WAKE` (the fast path used to read the word and answer `-EAGAIN`/`-ETIMEDOUT`); the shared-futex unit: on a `MAP_SHARED` page, a clone thread waiting *with* `FUTEX_PRIVATE_FLAG` (counted asleep through a self `CMP_REQUEUE` with the flag) is woken 0 by a `WAKE` without the flag and 1 by one with it, and the reverse pair for a waiter without -- the flag selects the key and both keys work |
| unix sockets | (the unix-sockets unit) `SOCK_SEQPACKET` on `AF_INET` and `SOCK_RDM` `-94`; a `SOCK_SEQPACKET` pair and listener: each send read alone, a short read, all of a send or none, the bound in number, the end; a path bound with a NUL-terminated `sockaddr_un` and connected with an unterminated one, a write before the accept, `accept4`'s peer of length 2, `getpeername` the path, `SO_PEERCRED` this pid, `openat` of the node `-6`; `sendmsg` with `SCM_RIGHTS` carrying a pipe's write end and `recvmsg` receiving a descriptor that writes into the pipe (`msg_controllen` 24, `cmsg_len` 20); the same with 8 bytes of control room: the bytes arrive, `MSG_CTRUNC`, `msg_controllen` 0; the client closed, the server reads 0; an abstract name bound, connected and read back from `getpeername`, `accept4(SOCK_NONBLOCK)` inherited; `socketpair`; a datagram by name with a nameless sender |
| random, sockets | `getrandom`: `RANDOM|INSECURE` and an undefined flag are `-EINVAL`, `INSECURE` (with and without `NONBLOCK`) returns 32; seeded, `NONBLOCK`, `RANDOM` and the default return 32 and `lxtest: getrandom: seeded` is printed; unseeded (`make test-entropy`), `NONBLOCK` with or without `RANDOM`, and with length 0, are `-EAGAIN` and `lxtest: getrandom: unseeded` is printed; a UDP socket bound to 127.0.0.1 sends `ping` to itself and `recvfrom` receives it with the sender's address; `getsockname` into a 4-byte buffer reports 16 and leaves a canary intact, and one connected to 127.0.0.1 and never bound says 127.0.0.1 and a port; `fstat` on the socket is `S_IFSOCK`; `setsockopt(SOL_SOCKET, SO_REUSEADDR)` 0; `close`; `socket(AF_UNIX)` accepted since the unix-sockets unit (the row above) |
| non-blocking sockets | `socket(SOCK_DGRAM\|SOCK_NONBLOCK)` bound to 127.0.0.1: `recvfrom` `-EAGAIN`, `F_GETFL` has `O_NONBLOCK`; a listener made non-blocking with `F_SETFL`: `accept4` `-EAGAIN`; a `SOCK_STREAM\|SOCK_NONBLOCK` client's `connect` is 0 or `-EINPROGRESS`, `accept4(SOCK_NONBLOCK)` polled until it returns a socket, a second `connect` `-EISCONN`, the accepted end's `recvfrom` `-EAGAIN` until `hey` arrives |
| unknown numbers | 510 (in the table, unimplemented) and 9999 (beyond it) both `-ENOSYS` |

`lxsig` (`tests/linux/lxsig.c`, milestone 10): a program that dies the
way its argument says; `rc.linux` runs every mode and echoes the status
the shell collected, and the harness requires each line:

| Mode | What | Marker |
|---|---|---|
| `term` | `kill(getpid(), SIGTERM)`, the default action | `lxsig term: 143` |
| `segv` | a store through a null pointer, no handler | `lxsig segv: 139` |
| `ill` | `ud2` / `udf #0` | `lxsig ill: 132` |
| `badret` | `rt_sigreturn` to `rip`/`pc` = `0x8000000000000000` (the SYSRET/IRETQ guard, `docs/kernel/process/invariants.md` P-S1) | `lxsig badret: 139` |
| `badstack` | `rt_sigreturn` to a non-canonical `rsp`/`sp`, then a push (`#SS` / a data abort) | `lxsig badstack: 139` |
| `group` | a second thread calls `exit_group(7)` while the main thread spins | `lxsig group: 7` |
| `lastthread` | the main thread `exit`s; the other thread `exit_group(5)`s | `lxsig lastthread: 5` |
| `session` | `setsid`, `getsid`, `getpgid` and `setpgid` answer for real rather than as the stubs they were before the kernel had process groups: a second `setsid` and a session leader's `setpgid` are both `EPERM` | `lxsig session: 0` |

`lxtest`'s auxiliary-vector section (roadmap 1.1 P4): its own vector
(static, so `AT_BASE` 0; `AT_PAGESZ` 4096, `AT_ENTRY` its `_start`, an
executable `PT_LOAD` holding it among `AT_PHDR`'s `AT_PHNUM` entries,
`AT_PHENT` 56, `AT_RANDOM`, `AT_EXECFN` its path, `AT_SECURE` 0,
`AT_HWCAP` `CPUID.1:EDX` on x86-64 and at least FP and ASIMD on AArch64,
`AT_HWCAP2` present, `AT_UID`/`AT_EUID` the ids); a child with real uid
1000 and effective uid 0 execs `lxtest exec-auxv`, whose `AT_SECURE` is 1;
and a child execs `lxnointerp`, whose `PT_INTERP` names
`/lib/ld-cosmo-missing.so.1`: `ENOENT`, and the child, still the old
image with its vector, exits 0. Prints `lxtest: auxv ok`.

## Shared libraries

`tests/dyn/` (roadmap 1.1 P4), built with `ports/busybox`'s `cc-dyn`
against musl's `libc.so`, `PT_INTERP` `/lib/ld-musl-$ARCH.so.1`, run by
`/etc/rc.linux` in every debug boot on both architectures:

- `dynhello`: the vector against what the program sees for itself
  (`AT_BASE` is `dladdr(printf)`'s base -- libc.so is the linker --,
  `AT_ENTRY` its `_start`, `AT_PHDR`/`AT_PHNUM` `dl_iterate_phdr`'s first
  object, `AT_EXECFN` `argv[0]`, `AT_SECURE` 0, `AT_HWCAP`, `AT_HWCAP2`
  present); the executable page aligned in `[USER_PIE_BASE, +2^40)` and
  libc.so above `USER_MMAP_BASE`; a write to the executable's RELRO page
  (an 8 KiB relocated table makes it at least a page) and, on x86-64, to
  libc.so's (the range musl protects; on AArch64 musl leaves the linker's
  own empty, `PAGE_SIZE` being 0 when it records it) kills a child with
  `SIGSEGV`; an RWX `mmap` is granted, an RWX `mprotect` of its own
  text is `EACCES`; a second thread's `__thread` variable is its own. Prints
  `dynhello: ok`.
- `dltest`: `dlopen("libdltest.so")` finds `/boot/tests/dyn/lib/
  libdltest.so` through its `RUNPATH`; `dlsym` of a function (42) and of
  data, `dlclose`; a missing library is `NULL` with `dlerror` naming it;
  `libtextrel.so` (an absolute address in `.text`, linked `-z notext`)
  gets its address written and its code run (`dltest: libtextrel.so
  relocated: 21`); with `LD_LIBRARY_PATH` naming a shadow library (answer 7) a run
  finds it, and a run with real uid 1000 and effective uid 0 (`AT_SECURE`
  1) finds the shipped one; two runs each of `dynhello addr` and `dltest
  addr` place libc.so, the executable and libdltest.so at different
  addresses (`dltest: aslr: ...`). Prints `dltest: ok`.

`hello_musl` (`tests/linux/hello_musl.c`): `uname`, `malloc`,
`strcpy`, `printf`, `free`, and prints `hello from musl on Linux x86_64
(pid N)`. Under the hood musl's start-up performs `arch_prctl`,
`set_tid_address`, `rt_sigprocmask`, `brk`, `mmap`, `ioctl(TCGETS)`
(answered since the terminal-modes unit, so the output is line-buffered
rather than held to exit),
`writev`, `exit_group`: the sequence a real Linux libc needs.

`lxlock` (`tests/linux/lxlock.c`), freestanding, run by `/etc/rc.linux` in
every debug boot: the file locks (`lxlock: posix ok`, `ofd ok`, `flock ok`),
the ioctls any descriptor takes and a second `listen` (`ioctl ok`), and
`clock_getres` (`clock ok`), then `lxlock: ok`. It needs nothing of this
kernel's, so it also runs on Linux, where it must pass too:
`clang -static -nostdlib -ffreestanding -o lxlock tests/linux/lxlock.c`.

`lxcalls` (`tests/linux/lxcalls.c`), the same kind of program and run after
it: `copy` (`sendfile` to a file, a pipe and a socket, `copy_file_range`,
the vectors at an offset), `size` (`fallocate`, `truncate`, the advisory
calls), `names` (`faccessat`, `renameat2`, `close_range`), `list` (300 short
names, and 60 open files in `/proc/self/fd`, read by `getdents64` in buffers of
32 KiB down to one record, each told once; `tools/short-names-probe.py` shows the
ones that were lost), `wait` (`wait4`
for a group, `waitid` for an exit, a stop and a continue, kept and collected,
`rt_sigtimedwait`), `sched`, `memory` (`MADV_DONTNEED`, beside a thread that
changes the range's protection too, `mlock`), `caps` and `others` (an
ordinary user, told of names in a directory of root's), each an `ok` line, then `lxcalls: ok`. It too passes on Linux, as root.

`lxdev` (`tests/linux/lxdev.c`), after that: `devices` (`/dev/random`,
`/dev/urandom`, `/dev/full`; where nothing seeded the generator, as in one
boot of `make test-entropy`, only that `/dev/random` says so to a read that
may not wait), `shm` (a file in `/dev/shm` that two processes
map), `names` (a file, an unlinked one, a memory file and a pipe opened
again by `/dev/fd/N`, and `/dev/stdout`), `maps` (`/proc/self/maps` and the
files beside it) and `settings` (`/proc/sys`), then `lxdev: ok`; on Linux too.

`lxbig` (`tests/linux/lxbig.c`) makes a program of 40 MiB whose code is at its
end and runs it (`program`; and one cut short, which must not run), touches
both ends of 8 GiB of address space (`space`), and opens 3,000 descriptors
and polls the last (`files`; skipped where the machine's maximum is lower),
then `lxbig: ok`; on Linux too.

`lxtimer` (`tests/linux/lxtimer.c`) makes timers and takes their signals:
`value` (what the signal carries, by a handler, `rt_sigtimedwait` and a
signalfd), `counter` (the processor's own counter, read without a call: on
ARM64 it runs at the rate that `CNTFRQ_EL0` says), `overrun` (expiries while it waits; a timer of 100 ns; one set anew), `share`
(three timers on one signal), `thread` (a signal to one thread, and a timer
on another thread's CPU time), `read` (the time left, a timer without a
signal, absolute times), `cpu` (nothing passes asleep) and `end` (deleted
while they run, a fork, what is refused); then it runs itself again and finds
none left, `lxtimer: ok`.

`lxwatch` (`tests/linux/lxwatch.c`) watches with inotify and holds every
event to its place in the order: `file`, `names` (entries made, moved with
one cookie, removed; a file opened before the watch), `gone` (a file deleted
while open, a directory, a file replaced), `masks` (a mask added to and
replaced, one event only, what is refused) and `queue` (`ppoll`, a short
buffer, repeats told once, the overflow after 16,384), then `lxwatch: ok`.
Both pass on Linux too, which is where the expected order comes from.

`lxseccomp` (`tests/linux/lxseccomp.c`) puts filters on itself, each part in
a process of its own: `refuse` (an error of the filter's choosing, both halves
of an argument, two filters at once, a child's, what is refused), `trap`
(`SIGSYS` and what it carries, also for a number nobody has; without a
handler, and blocked, it ends the process), `kill`, `strict`, `threads` (a
thread made before, reached by TSYNC, and one made after; one with a filter of
its own that stops TSYNC; one that ends alone) and `exec` (the program run
again still has them), then `lxseccomp: ok`; on Linux too.

`lxns` (`tests/linux/lxns.c`) is what a container is made of, in
thirteen parts: `binds` (a directory and a file mounted twice, read-only through
one name, moved, and as `mountinfo` tells it), `here` (a tmpfs with options
on `.`, and a mount that runs nothing), `overlays` (two layers
and one to write in: what is seen, copied up, taken away, made again,
renamed and refused, the layers as they were, and a file of theirs run,
watched, bound and read while another copies it), `root` (`pivot_root` in a
namespace of its own, with two more processes that go along, and that the
machine's is untouched), `name`,
`processes` (number 1 and 2 inside, `/proc` saying the same, an orphan
adopted by 1, what 1 is not ended by and what it waits for, and everything
ended with it),
`memory` (one key, two segments), `files` (what `/proc/PID/ns` reads as
and leads to, a namespace kept by a mount with no process in it, one that
may not hold itself, and a file of `/proc` that one namespace covers and
another reads on),
`terminals` (a `devpts` of its own, numbered from 0, with its options),
`programs` (`/proc`: 6,000 bytes of arguments, the file of a program whose
name is gone, an open file's name, and a read-only mount that opening it
again by that name does not get round),
`threads` (mounts, a root, a directory and a `umask` of one thread of two, what a
thread and a child of its own see, and the other thread none of it; and what
is left in `/proc` of a first thread that has ended),
`join` (another process entering all of a running one's), and `refused`
(files that are no namespaces, kinds that are not there, and a caller
without the privilege); then `lxns: ok`. The boot test asks for each
line. It ends whole domains, so it is run inside the system only.

`lxpriv` (`tests/linux/lxpriv.c`) is what a container's first process gives up
and keeps, in five parts: `parts` (eleven capabilities kept: what each is for
goes on, the rest is refused, none comes back, and `/proc/self/status` says the
same), `bound` (one dropped from the bounding set, gone in the next program),
`named` (`O_PATH`: what may be done with a file that was not opened, and that
a pipe's or a device's driver hears nothing of it), `run`
(`execveat` by a descriptor and from a directory, and what it refuses) and
`orphans` (who takes in a process whose parent ended, and the signal it asked
for); then `lxpriv: ok`. It passes on Linux too, as root.

`lxcgroup` (`tests/linux/lxcgroup.c`) limits sets of processes
(`docs/kernel/process/cgroups.md`), in eight parts: `tree` (groups as
directories, controllers handed on, what is busy, what cannot be written,
and no more of them than may be), `number` (a third
fork refused), `memory` (a program that takes 32 MiB of 8 ended, one that
takes 4 not, and 2 MiB in a file counted until it is unlinked; four that
take and give back more than there is, of which none ends by a fault; and
all of a group ended at the limit of the one above it), `time` (a
fifth of a processor for one that never rests; three programs of one
group against one of another with three times its weight), `stop` (a
counter that stands still while frozen, a frozen group ended, and twenty
times one whose processes make others all the time),
`watch` (inotify hears that a group is empty, and that one whose process
sleeps in the kernel stands still), `devices` (programs that say
no to one device each, on a group and the one in it, replaced, listed and
taken off; what is no program; who may not) and `view` (a cgroup
namespace, whose own limits cannot be raised from inside, and which cannot
be left by a mount that shows more); then
`lxcgroup: ok`. It ends groups, so it is run inside the system only.

`lxnet` (`tests/linux/lxnet.c`) gives processes networks of their own
(`docs/kernel-services/network/netns.md`) and does with them what a
container tool does, in nine parts: `own` (a new one has `lo` alone, and
down; one port taken in both), `pair` (UDP and 256 KiB of TCP between two
joined interfaces, which go when the network of one ends), `join` (one
thread of a program enters another network and the rest stay; an open file
keeps one that nobody is in), `bridge` (two networks to one another and to
the machine), `out` (`ping` of QEMU's router through the machine, refused
until `ip_forward` is 1, and what a container answers to the machine then),
`moves` (names and places that are refused, an interface up at once where it
goes), `leaves` (all that a program sent before it ended arrives; a zombie is
in no network), `wall` (a rule that one network's firewall has
and the machine's has not) and `refused`; then `lxnet: ok`. It changes the
machine's network for its time, so it is run inside the system only.

`lxtrace` (`tests/linux/lxtrace.c`) traces its own children: `calls` (seen
going in and out, a result changed, one not made), `memory` (words, vectors
that end early, a breakpoint in code the child may not write and its parent
does not see, two single steps; on x86-64 an FS base that is no address, refused),
`signals` (dropped, changed, let through,
one that is ignored by default; a read that a dropped one cut short goes on),
`events` (fork, clone, exec and exit, and an exec without the option),
`stranger` (seized while it runs, interrupted, a group's stop listened to, let
go, attached, killed), `end` (a tracer that ends, with `EXITKILL` and without;
one that is not the parent hears of the end first), `filter` (a seccomp filter
asks, the call becomes another) and `late` (a stop signal blocked when it came
stops the process when it is unblocked), then `lxtrace: ok`; on Linux too.

`lxmsg` (`tests/linux/lxmsg.c`) asks things of one send or receive, on TCP,
UDP and both kinds of unix socket: `peek` (the bytes stay), `wait`
(`MSG_DONTWAIT`; `MSG_WAITALL` across a writer's pieces and to the end),
`trunc` (a datagram's whole length, a stream's bytes thrown away), `limits`
(`SO_RCVTIMEO` and `SO_SNDTIMEO`: receive, accept, send), `many` (`sendmmsg`,
`recvmmsg`), `close` (`SO_LINGER` with seconds and with none,
`SO_BROADCAST`), `both` (an IPv6 socket that serves IPv4: the names it gives,
the port it holds in both, as a client, with datagrams; one of IPv6 alone) and
`share` (`SO_REUSEPORT` listeners and datagram sockets each get flows;
`SO_REUSEADDR`; a listener's port while its connections live), `marks`
(`IP_TTL` and `IP_TOS` as a raw socket finds them, in an echo and in the header
an error quotes; every option's range and length) and `queue` (a datagram
socket's `SO_RCVBUF` and `SO_SNDBUF`, and how many datagrams wait) and `room`
(room for descriptors, and a receive that brings none or is refused), then
`lxmsg: ok`; on Linux too.
`tools/lx-msg-flags-probe.py` proves the first two against the old answers.

`lxfuzz` (`tests/linux/lxfuzz.c`) makes random calls: each seed is a child
with descriptors of every kind and memory full of numbers and structures, and
the same seed makes the same calls; several threads of it can do so at once. It is no part of a boot's test: it says
only how many children ended, and what counts is that the kernel lives.
`tools/call-fuzz-probe.py` runs it in a virtual machine, on either
architecture, as a user or as root. Never run it elsewhere: as root it damages
the system it runs on.

`lxlow` (`tests/linux/lxlow.c`) is linked at 2 MiB, where lld puts a program
that is not position-independent when nothing says otherwise: `runs`, and
`lowest` (memory at 64 KiB, the first address there is), then `lxlow: ok`; on
Linux too.

`lxtask` (`tests/linux/lxtask.c`) looks at programs from outside, as debuggers
and `top` do: `threads` (`/proc/<pid>/task` has the three there are, each with
its own `stat`, `status` and `comm`; one thread names another; `thread-self`; a
thread that ends is gone), `memory` (`/proc/<pid>/mem` of the program itself,
across pages and at an address with nothing, and of a child it traces),
`layout` (`personality(ADDR_NO_RANDOMIZE)`: the stack, the break and a mapping
of two runs are the same, and without it not) and `crowd` (300 children are each
told once by a listing of `/proc` while some of them end), then `lxtask: ok`; on
Linux too. `tools/proc-listing-probe.py` proves the last against the listing
that stopped at 256.

`lxjit` (`tests/linux/lxjit.c`) writes code and runs it in memory that is
writable and executable, as V8 and Java do: `turns` (written, run, written over
200 times, by `mmap` and by `mprotect`, and back to each of the two alone),
`beside` (code that writes the page next to its own), `threads` (one runs a
page's code while another adds to the page), `fork` (each process its own code,
from a page in either turn), `file` (a private mapping of a file; the file stays
as it was), `shared` (one process writes, the other runs), `read` (the kernel
writes the code) and `self` (code that writes its own page: Linux lets it, here
it ends by `SIGSEGV` and the test says `lxjit: no page is both at once`, which
the boot test requires), then `lxjit: ok`; on Linux too, but for that line.

`lxspec` (`tests/linux/lxspec.c`) asks how far the processor may run ahead:
`ask` (the calls and `/proc/self/status`), and where there is a switch `change`,
`heirs` (threads and children) and `exec`; on AArch64 `bit` (`PSTATE.SSBS` and
`PSTATE.DIT` in a signal's frame and after it), then `lxspec: ok`; on Linux too,
but that a program there starts with store bypass on, and that what a signal's
handler asked for ends with the handler.

`lxnetlink` (`tests/linux/lxnetlink.c`) asks for the network by netlink:
`ports`, `links` (all of them, one by its name, one there is not), `addrs` (as
musl asks, with one byte behind the header), `routes`, `reads` (`MSG_TRUNC`,
`MSG_DONTWAIT`, `poll`), `refused` (an unknown message, another protocol, a change
by a user) and `news` (one socket changes `lo`'s MTU and another hears of it),
then `lxnetlink: ok`; on Linux too, in a network of its own.

`lxsysfs` (`tests/linux/lxsysfs.c`) reads `/sys`: `files`, `lists` and `dmi`, then
`lxsysfs: ok`; on Linux too
([/sys](../../kernel-services/filesystem/sysfs/testing.md)).

`lxdgram` (`tests/linux/lxdgram.c`) asks what came with a datagram and what became
of one: `came` and `came6` (the address and interface, the limit, the class, the
time; IPv4's on a socket for both), `room` (a control buffer too small, cut where
Linux cuts), `sends` and `sends6` (one message's own source, limit and class, and
what is refused), `failed` and `failed6` (a refusal read from the error queue with
the packet's bytes, connected or not) and `whole` (`IP_MTU_DISCOVER`, `IP_MTU`),
then `lxdgram: ok`; on Linux 6.18 too, where the three about IPv6 have not run: the
machine at hand has none, and they follow Linux's source.

`lxpath` (`tests/linux/lxpath.c`) opens directories with `O_PATH`: `walk` (from
the root by one name at a time; files read, made and removed through one; listed
once it is opened again), `closed` (`-EBADF` for what is on the descriptor),
`refused` (a file, a link, a name that is not there) and `rights` (as another
user: a directory that may be passed through but not read, and one that may not
be entered), then `lxpath: ok`; on Linux too. `tools/o-path-probe.py --old` shows
the first open refused.

`lxraw` (`tests/linux/lxraw.c`) opens what `ping` and `traceroute` open, over the
loopback interface: `echo` and `echo6` (a request and its answer, ICMPv6's checksum
filled in), `filter`, `names` (bound and connected), `group` (`IP_MULTICAST_IF`, which
`ping -I` sets before it binds), `closed` (the answer to a
datagram for a port nobody has) and `refused`, then `lxraw: ok`; on Linux 6.18 too,
without IPv6, which the machine at hand lacks.

`lxswap` (`tests/linux/lxswap.c`) swaps to the test disk and gives it back:
`refuse` (no header, a header cut short, no disk, a flag that is none, a user
without the privilege), `on` (`/proc/swaps`, `/proc/meminfo`, `sysinfo`, and
the disk refused to a mount and a raw write), `out` (`MADV_PAGEOUT`, what comes
back, and what was given up while it was away), `fork`, `code`, `race` (two
threads count in 64 pages while a third sends all of them out, eight times),
`limit` (a program that may have 1 MiB in memory uses 3.5), `locked` (`mlockall`) and
`off`, then `lxswap: ok`. `lxswap need MIB [swap]` is for
[`tools/swap-probe.py`](../../kernel/memory/testing.md).

`lxdisk` (`tests/linux/lxdisk.c`) uses the test disk by its file in `/dev` and
leaves on it what it found: `node` (`stat`, `/sys` and `/proc/partitions` agree),
`bytes` (any place and length, the disk's end), `asks` (the `BLK*` requests and
`HDIO_GETGEO`), `refused` (another user, a file open for writing only) and `swap`
(BusyBox's `mkswap`, `swapon`, `swapoff` and `blockdev`, and no write to a disk
that is swapped to), then `lxdisk: ok`.

`lxext` (`tests/linux/lxext.c`) puts volumes that another system made on the test
disk and mounts them: `journal` (ext4, its last change only in the journal), `old`
(ext2, whose type BusyBox's `mount` finds), `circle` (directories below
themselves), `card` (exFAT), `disc` (ISO 9660, with a directory that was moved),
`file` (the same image from a file, as a loop device, and a file written to as one),
`drive` (one in a USB drive, with `QEMU_USBCD=on`) and `refused` (every write, a
volume with a feature the reader does not know), then `lxext: ok`.

`test_seccomp` (`make host-test`) holds the checker, the interpreter and the
threads' filters to their rules and every filter's memory to its return, and
`fuzz_seccomp` (`make fuzz`) runs each accepted program a second time in a slow
reader that proves every step stays inside.

**Hard links** (roadmap 1.2 A2, VFS-4), in `lxtest` beside the symbolic-link
cases: `link` (x86-64) or `linkat` gives `/tmp/lxtest.txt` a second name with
the same inode and `st_nlink` 2; again is `-EEXIST`, a directory `-EPERM`, an
unknown flag `-EINVAL`, and a name in `/proc` `-EXDEV`; `linkat` of a symbolic
link is that link (`S_IFLNK` without following), and with `AT_SYMLINK_FOLLOW`
the file it names (`st_nlink` 3); after the extra names go the file is back to
one link.

**Directory descriptors** (the dirfd unit,
`docs/audit/next-subsystem-dirfd.md`), in `lxtest` while it holds a
descriptor for `/tmp/lxdir`: `openat`, `newfstatat`, `faccessat`,
`mkdirat`, `symlinkat` and `readlinkat` (and `readlinkat` of an absent
name answering `-ENOENT`, not `ENOSYS`), `mknodat`, `unlinkat`, and
`renameat` from one descriptor to another and back -- **every effect
cross-checked by absolute path**, because an `*at` call that quietly
resolved from the working directory would still succeed and only the
absolute check says which directory it acted in. Then a regular file as
a base is `-ENOTDIR` and a closed descriptor `-EBADF`; `fchdir(dfd)`
makes `getcwd` answer `/tmp/lxdir`, a relative open find `moved`, and
`chdir("..")` land in `/tmp`; `fchdir` of a regular file is `-ENOTDIR`;
a directory opened through a symbolic link -- an absolute one, and a
relative one, whose spelling a restart at `/` would not erase --
resolves lookups and `fchdir`s with its own path (`getcwd` answers
`/tmp/lxdir`, not the link), and so does `/tmp/lxdeep/..` (a link to a deeper directory, then
`..`), which a lexical name called `/tmp` -- the dirfd unit refused both
(`-ENOENT`, no coherent name); the cwd-name unit named them. **The
working directory's name** (the cwd-name unit, P32): after
`chdir("/tmp")`, six `chdir`s through `/tmp/lxcnl` (an absolute link to
`/tmp/lxcn/deep`) and `/tmp/lxcnr` (a relative one) -- the link, `..`,
back to `/tmp`, the relative link, `/tmp/lxcnl/..` and
`deep/../../lxcnl` -- each followed by `getcwd` against the expected
path and `newfstatat` of `.` and of that name agreeing on the inode. **Rights** (`dirfd-rights`, a kernel test driving
`init --probe dirfd-narrow` and `dirfd-wide`): `lxcwd narrow` and
`lxcwd wide` receive the same directory at fd 5, `READ` only or with
init's own rights; lookups work in both, and so does opening the child
directory `sub` through it. Under the first, every change of an entry
(`mkdirat`, `unlinkat`, `renameat`, a creating `openat`, `symlinkat`),
an `O_WRONLY` open of `f`, and a `mkdirat` through `sub` are `-EBADF`,
and init finds none of their effects afterwards; under the second,
`mkdirat` and `unlinkat` succeed both at fd 5 and through `sub`.

`lxcwd` (`tests/linux/lxcwd.c`, the cwd-hold unit,
`docs/audit/next-subsystem-cwd-hold.md`): the held-walk racer at the
Linux door, and the first test of the cwd use-after-free there. Not run
from `rc.linux`: the kernel test `cwd-hold-linux` arms the seam for the
name `lxcwd` and spawns it through `init --probe cwd-hold-linux:<pass>`,
because a kernel-created process is always native. Two `clone`d threads
in the `lxtest` shape: A `openat(AT_FDCWD, "f")`, the program's one
relative walk; B, by absolute paths only, `chdir`s to `d2` (`capture`:
A's open must succeed) or first `unlinkat`s `d1/f` and `unlinkat(AT_REMOVEDIR)`s
`d1` (`outlive`: A's open must be `-ENOENT` and the process must live).
The native racer's third pass, `swapfirst`, is not here: it gates the
walker on `debug.cwd_hold`, and a Linux program has no sysctl. Prints
`LXCWD: <pass> ok`; exit codes above 10 name the failing step.

## `/etc/rc.test`, Linux section

After the package section, `rc.test` runs `/etc/rc.linux` when
`/boot/tests/linux/lxhello` exists (both architectures since milestone
10): `lxhello || exit 1`, `lxtest || exit 1`, `dynhello || exit 1`, `dltest || exit 1`, the
eight `lxsig` modes each followed by `echo "lxsig <mode>: $?"`, then,
in an inner `sh -c` that exits 0 when `hello_musl` is absent, `hello_musl`
and `epoll_musl`, each failing the section when it fails. A failing
Linux program therefore also fails `SHTEST`.

The harness requires in self-test builds (`LINUXTEST_MARKERS`):

| Marker | From |
|---|---|
| `^hello from linux abi$` | `lxhello` |
| `^LINUXTEST: PASS$` | `lxtest` |
| `^lxtest: auxv ok$` | the vector, `AT_SECURE`, a missing interpreter |
| `^dynhello: ok$`, `^dltest: libtextrel\.so relocated: 21$`, `^dltest: aslr: `, `^dltest: ok$` | shared libraries (`tests/dyn/`) |
| `^lxsig <mode>: <status>$` (eight lines) | `lxsig` through `rc.linux` |
| `^hello from musl on Linux x86_64 \(pid \d+\)$` (`MUSL_MARKER`) | `hello_musl`; required only when the environment has `HAVE_MUSL=1`, which `make test` sets from `tests/linux/linux.mk` |
| `^epoll musl: auto-removal ok$` (`EPOLL_MUSL_MARKER`) | `epoll_musl` (`tests/linux/epoll_musl.c`, built and run as `hello_musl` is): an event loop's assumption through musl's wrappers -- a pipe's reader registered in an epoll set and closed without `EPOLL_CTL_DEL` leaves the writer with `EPIPE` (`SIGPIPE` ignored), a socket pair's registered end closed leaves its peer at end-of-file, a `dup` keeps the registration until the last close (the epoll-close unit, invariant A9); then a set in a set: the outer sees the inner's member become readable and adding the outer to the inner is `ELOOP` (the epoll-callback unit) |

Release builds run no `rc.test`, so the Linux programs run only in
self-test builds (the release image still carries them).

## Building `hello_musl`

`linux.mk` sets `MUSL_GCC ?= $(shell command -v musl-gcc)` and
`HAVE_MUSL := $(if $(MUSL_GCC),1,0)`; with a compiler the rule is
`$(MUSL_GCC) -static -Os -o hello_musl hello_musl.c`. The CI runner
installs `musl-tools` (`.github/workflows/ci.yml`), so CI always builds
and requires it. On macOS there is no `musl-gcc`; a wrapper that
compiles inside an x86-64 Alpine container serves, since Alpine's `gcc`
is a musl toolchain:

```sh
# musl-gcc-docker.sh: musl-gcc -static -Os -o OUT SRC, run in alpine (gcc + musl-dev)
docker build --platform linux/amd64 -t cosmoos-musl-builder - <<'EOF'
FROM alpine:3.20
RUN apk add --no-cache gcc musl-dev
EOF
# ... parse -o OUT and SRC, then:
docker run --rm --platform linux/amd64 -v "$srcdir":/src:ro -v "$outdir":/out cosmoos-musl-builder \
  sh -c "gcc -static -Os -o /out/$(basename "$out") /src/$(basename "$src")"
```

```sh
make MUSL_GCC=/path/to/musl-gcc-docker.sh test
```

`HAVE_MUSL` then becomes 1 and the harness requires the musl line. The
binary is about 200 KiB, static, with a `PT_GNU_STACK` and four
`PT_LOAD` segments; the kernel's loader accepts it as it is.

## Results as of milestone 10 (2026-09-06)

A record of that date. `lxinterp` and `lxdyn` were removed by roadmap
1.1 P4; today's markers are `dynhello: ok` and `dltest: ok` ("Shared
libraries", above).

| Configuration | Result |
|---|---|
| x86-64 debug, `-smp 4` and `-smp 1` | `SELFTEST: PASS (124 tests)`, `LINUXTEST: PASS`, `lxinterp: ok`, `lxdyn: ok`, the eight `lxsig` lines, `SHTEST: PASS` |
| AArch64 debug | the same set (the Linux section now runs there) |
| release, both | PASS (Linux programs present, not run) |

## Results as of Phase 11

| Configuration | Result |
|---|---|
| debug, `-smp 4` | PASS: `SELFTEST: PASS (62 tests)` including `linux-elf`, `hello from linux abi`, `LINUXTEST: PASS`, `SHTEST: PASS` |
| debug with `MUSL_GCC` (docker wrapper) | PASS including `hello from musl on Linux x86_64 (pid N)` |
| debug, `QEMU_SMP=1` | PASS |
| release | PASS (Linux programs present, not run) |
| `make test-crash`, `MODULE_SIG_ENFORCE=0` | PASS |
| `make host-test` | `linux ok` |
| `make analyze`, `make reproducible` | clean, `reproducible: yes` |

## Gaps

No futex contention test beyond two waiters and one requeue. No
hostile-pointer sweep over the Linux table comparable to `init
--selftest`. No test of `brk`'s 1 GiB cap, of `MAP_FIXED` over the heap,
of a blocking TCP transfer through the Linux socket calls (the
non-blocking handshake and one datagram are covered), of `wait4` on a
real child (Linux processes cannot spawn yet), of two Linux processes
alternating their thread pointers, of a handler interrupted by a second
signal, of `SIGKILL` against a thread blocked in `futex_wait`, or of
`AVX` state across a handler. `hello_musl` is the only foreign-toolchain
binary and runs only where `musl-gcc` exists (CI, x86-64); a larger
program (a shell, `busybox`) is the natural next fixture once
`execve` exists (fork arrived with roadmap M3). Since roadmap 1.1 P4 the interpreter is musl's own
(`tests/dyn/`); there is no vDSO.
