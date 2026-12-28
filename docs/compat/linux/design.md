# Linux compatibility: design

## Personality selection

`elf_validate` gains a scan of `PT_NOTE` segments: a note with name
`CosmoOS\0` (namesz 8) and type 1 sets `info->cosmo_note = true`. The
loader also records `info->phdr_vaddr` (the virtual address of the
program header table when it lies inside a `PT_LOAD`, else 0),
`info->phnum` and `info->phent` for the Linux auxiliary vector.
`process_create_from_elf` sets `p->pers = (info.cosmo_note || parent ==
NULL) ? &personality_native : &personality_linux`: a process without a
parent was created by the kernel (`init`, the self-test children) and is
native whatever its image. The note is emitted by `crt0.S`:

```asm
    .section .note.cosmo, "a", @note
    .balign 4
    .long 8, 4, 1            /* namesz, descsz, type */
    .asciz "CosmoOS"         /* 8 bytes with the NUL */
    .long 1                  /* desc: ABI version */
```

and `user.ld` places `.note.cosmo` in a `PT_NOTE` program header that
overlaps the read-only load segment. A binary that lacks it is treated
as Linux; nothing else is inspected (a Linux static binary has no
distinguishing mark either; `EI_OSABI` is 0 in both).

`user.ld`'s text segment is declared `PT_LOAD FILEHDR PHDRS` and the
sections start at `0x400000 + SIZEOF_HEADERS`, so the ELF header and
the program header table are part of the loaded image (headers at
`0x400000`, the table at `0x400040`) and `info->phdr_vaddr` is non-zero
for native and test programs alike; a program's entry is therefore no
longer exactly `0x400000`. A Linux libc walks `AT_PHDR` at start-up
(musl's `__init_tls` looks for `PT_TLS`), so a zero there would fault
before `main`.

## The Linux process

Everything is shared with a native process: `struct process`, handles,
the address space, exit and kill. Personality-specific state lives in a
small block hung off the process:

```c
struct linux_state {                 /* process->linux, allocated by linux_process_init for Linux processes */
    uint64_t brk_start, brk;         /* heap: a random page above info.hi (M5); the mapping moves in pages */
    uint64_t clear_child_tid;        /* set_tid_address (stored; no threads exit yet) */
    uint64_t sigmask;                /* rt_sigprocmask */
    struct lx_sigaction act[64];     /* rt_sigaction: handler, flags, restorer, mask (32 bytes each) */
    struct lx_stack_t altstack;      /* sigaltstack: ss_sp, ss_flags, ss_size */
    unsigned unknown_syscalls;       /* diagnostics */
};
```

`process` also records `image_end` (`info.hi`) for every process; the
Linux state's `brk_start` is its page-rounded value plus a random number
of pages below 2^13 (roadmap M5, `docs/kernel/process/design.md` §4a).

The initial stack for a Linux process is built by the same
`build_initial_stack` with a personality flag: the auxiliary vector
becomes the Linux one (`AT_PHDR`, `AT_PHENT` 56, `AT_PHNUM`, `AT_PAGESZ`
4096, `AT_ENTRY`, `AT_RANDOM` pointing at 16 random bytes placed among
the strings, `AT_UID/EUID/GID/EGID` from the credentials, `AT_SECURE`,
`AT_HWCAP` and `AT_HWCAP2`, `AT_CLKTCK` 100, `AT_NULL`; the whole table
is under "The auxiliary vector" below). The string and pointer area
now spans two populated pages (`INITIAL_STACK_PAGES` 2, written byte by
byte through the direct map since the two frames need not be adjacent)
so that `COSMO_ARG_MAX` arguments fit with the larger vector; the 16
random bytes are placed for every process, native ones simply do not
point at them.

### Thread pointer

`arch_prctl(ARCH_SET_FS, addr)` stores `addr` in `thread->tls_base`
(canonical user address required) and writes `MSR_FS_BASE` at once;
`arch_thread_switch_prepare` writes `MSR_FS_BASE` from `next->tls_base`
whenever `next` belongs to a process (kernel threads never touch `%fs`,
so a stale base is harmless there and the write is skipped). `ARCH_GET_FS`
copies it out. `%gs` is not offered (`ARCH_SET_GS` returns `-EINVAL`):
the kernel owns `GS_BASE` through `swapgs`.

### brk

`brk_start` is a random page among the 2^13 after the highest loaded
segment (ASLR, roadmap M5); `brk` starts equal to it. `brk(0)` returns the current value; `brk(addr)` maps
`[page_up(brk), page_up(addr))` anonymous read-write when growing (fails
with the old value returned, as Linux does, when the range is taken or
memory runs out; the region is capped at 1 GiB above `brk_start`) and
unmaps `[page_up(addr), page_up(brk))` when shrinking, then returns the
new `brk`. Growth merges into the existing heap region and a shrink
splits it (`docs/kernel/memory/design.md` §6.3), so shrink and regrow
in any order keep working; a shrink that fails (it cannot on a
well-formed heap) leaves the break unchanged.

### mmap family

Flags translate: `MAP_ANONYMOUS` (0x20) or a file (since the file-regions
unit: "Dynamic executables" below); the type in the low four bits must
be `MAP_PRIVATE` (2), `MAP_SHARED` (1) or `MAP_SHARED_VALIDATE` (3,
shared), anonymous or not, else `-EINVAL` as Linux says (a shared
anonymous mapping is an unnamed ramfs file of the mapping's size, as
Linux's shmem, so a fork child shares it -- before M3 it was private,
there being no `fork` to share it with; a file mapping is copy-on-write
or the file's own pages, respectively),
`MAP_FIXED` (0x10) forces the address (and
unmaps what was there, as Linux does: `vm_user_unmap` then map),
`MAP_NORESERVE`/`MAP_STACK`/`MAP_POPULATE` ignored. `PROT_*` bits equal
the native ones; `PROT_NONE` reserves and traps. A hint that is not page
aligned is ignored, not an error. `munmap` takes any range and skips
unmapped pages (0); `mprotect` takes any range whose pages are all
mapped, splitting and merging regions, and is `-ENOMEM` across a hole,
as on Linux; a `MAP_FIXED` mapping replaces whatever was there.

#### Writable and executable memory

`PROT_WRITE|PROT_EXEC` is granted, by turns: a page of such memory is
writable until an instruction is fetched from it, and executable until it is
written ([design](../../kernel/memory/design.md#9-writable-and-executable-by-turns-turncee)).
V8 and Java's compiler ask for it, and so does musl for a library with text
relocations. A program sees three differences from Linux: a turn costs a
fault, so code and data that are written all the time are better in different
pages; an instruction that writes the page it is in ends the program with
`SIGSEGV`; and the program's own text cannot be made writable (`EACCES`).

### futex (`kernel/ipc/futex.c`)

A native primitive: `futex_wait(space, uaddr, val, timeout_ns,
private)` and `futex_wake(space, uaddr, n, private)`. One table of 64
buckets hashed by the **key** -- since the shared-futex unit what the
word maps: `(space, uaddr)` for a word in the process's own memory,
`(vnode, file offset)` for a word in a `MAP_SHARED` file mapping, so
two processes sharing a page share the futex (`docs/kernel/ipc/api.md`,
invariant I7). Each waiter is a `struct futex_waiter { key, bucket,
thread, woken, timed_out }` on the bucket list; each
bucket carries a `wake_seq`. `wait`: lock the bucket, read `wake_seq`,
unlock; `copy_from_user` the word with no lock held (a demand fault may
allocate, a fatal fault kills the process: neither may happen under a
spinlock, which `might_sleep` in `copy_from_user` enforces); compare with
`val` (`-EAGAIN` on mismatch); lock, and if `wake_seq` changed return 0
(a wake ran between the compare and the enqueue; a spurious return the
futex contract permits and musl retries), else enqueue; unlock;
`wait_event_killable` with an optional timer (`-ETIMEDOUT`; a kill gives
`-EINTR`); dequeue. `wake`: lock, bump `wake_seq`, mark and wake up to `n`
waiters of that key, return the count. No wake is lost: a
wake that ran after the waiter's read of the word bumped the sequence the
waiter checks before sleeping (`docs/kernel/lockdep/design.md`, "futex"). The Linux call accepts `FUTEX_WAIT`
(0), `FUTEX_WAKE` (1), the requeues and the bitset forms, with
`FUTEX_CLOCK_REALTIME`; other operations return `-ENOSYS`.
**`FUTEX_PRIVATE_FLAG` (128) is honoured both ways**: set, the key is
this process's without a lookup (the program's promise that nobody
outside it can see the word, and the cheaper path); clear, the word is
classified by what it maps, so a `PTHREAD_PROCESS_SHARED` mutex in a
`MAP_SHARED` page -- musl clears the flag for one -- is shared. This
door used to mask the flag out, and every futex was private; the
shared-futex unit ended that.

### Signals, stage 1

`rt_sigaction(sig, act, oldact, sigsetsize 8)` stores and returns
32-byte `struct k_sigaction` records (`handler`, `flags`, `restorer`,
`mask`) for signals 1..63 (`EINVAL` for `SIGKILL`/`SIGSTOP` with a
non-NULL `act`); `rt_sigprocmask` keeps a mask; `sigaltstack` keeps the
record. None of it influences delivery: there is none. `kill(pid, sig)`
and `tgkill` translate to `process_kill` (Linux and native signal
numbers coincide for 1..31; a real-time signal is delivered as
`SIGKILL`), and the target's exit status becomes `128 + sig` natively,
which the Linux `wait4` encodes as "terminated by signal `sig`".
`kill(pid, 0)` is an existence probe; a target with another uid is
`-EPERM` unless the caller holds `PRIV_PROC` (roadmap M5; uid 0 alone
does not).

### Files

| Linux | Translation |
|---|---|
| `read`, `write`, `pread64`, `pwrite64` | the native handle path (`file_read`/`file_pread` or the object's `read`/`write` for pipes, console, sockets); Linux and native share the handle table |
| `readv`, `writev` | up to 1024 iovecs (each validated); `readv` loops and stops at the first short transfer; `writev` is one write of the gathered vector, as on Linux (64 KiB per object call) |
| `open`, `openat(AT_FDCWD, ...)`, `creat` | Linux `O_*` (octal Linux values) mapped to `COSMO_O_*`, `O_NONBLOCK` included since the named-pipes unit (a FIFO's open rules and per-open mode); `O_CLOEXEC` marks the handle close-on-exec (roadmap M3), `O_NOCTTY`, `O_LARGEFILE` accepted and dropped; a `dirfd` other than `AT_FDCWD` is resolved by `at_base` (the dirfd unit) |
| `close`, `lseek`, `dup`, `dup2`, `dup3`, `pipe`, `pipe2` | direct; `pipe2(O_NONBLOCK)` sets both ends non-blocking, `O_CLOEXEC` marks both close-on-exec; `dup3` takes `O_CLOEXEC` (any other flag `-EINVAL`); `dup` and `dup2` start without it |
| `fstat`, `stat`, `lstat`, `newfstatat` | `struct cosmo_stat` → Linux `struct stat` (144 bytes: `st_dev` the mount's id as `makedev(0, id)` (roadmap 1.1 P4), `st_ino`, `st_nlink`, `st_mode` = type bits (`S_IFREG` 0100000, `S_IFDIR` 040000, `S_IFCHR` 020000, `S_IFIFO` 010000, `S_IFSOCK` 0140000) or permission bits, uid, gid, `st_size`, `st_blksize` 4096, `st_blocks`, times as `timespec` from `mtime_ns`/`ctime_ns`); `AT_EMPTY_PATH` with an fd is `fstat` |
| `getdents64` | native `getdents` records → `linux_dirent64` (`d_ino`, `d_off`, `d_reclen`, `d_type`, `d_name`), through two kernel buffers; the native name starts at byte 12 of its record (`offsetof(struct cosmo_dirent, name)`, not `sizeof`, which is 16), `d_type` is mapped to Linux's `DT_*` values (`DT_REG` 8, `DT_DIR` 4, `DT_CHR` 2, `DT_FIFO` 1, `DT_SOCK` 12), each output record is the 19-byte header plus the NUL-terminated name padded to 8 bytes, and `d_off` is the offset of the next record in the buffer. A Linux record of a short name is half as long again as the native one, so the entries are counted in Linux's form as they are read (`file_readdir_as`): one that was read and then did not fit would be lost |
| `mkdir`, `mkdirat`, `mknodat` (`S_IFIFO`, the named-pipes unit; `S_IFCHR`, the container-devices unit; `S_IFSOCK` `-EINVAL`, the rest `-EPERM`), `rmdir`, `unlink`, `unlinkat` (`AT_REMOVEDIR`), `rename`, `renameat`, `chdir`, `getcwd`, `access`, `faccessat`, `fsync`, `fdatasync`, `sync`, `umask` | direct or trivial (`access` is a `stat`); `umask` sets the process's own mask and returns the old one, inherited by fork and spawn, applied by `open(O_CREAT)`, `mkdir` and `mknod` here (roadmap M3; it returned 022 before and nothing applied it); `mkdir` of `.` or `..` is `-EEXIST` (roadmap M3) |
| `chmod` (x86-64), `fchmod`, `fchmodat`, `fchmodat2` (roadmap M3) | `vfs_setattr(VFS_SET_MODE)` on the node the path names from the directory descriptor (a symbolic link with `AT_SYMLINK_NOFOLLOW` is `-EOPNOTSUPP`, as Linux) or on the descriptor's file, whose handle needs `MANAGE` (`-EPERM` without it) |
| `chown` and `lchown` (x86-64), `fchown`, `fchownat` (shell completeness S4) | `vfs_chown` on the node the path names (`AT_SYMLINK_NOFOLLOW`, and `lchown`, change a link itself) or on the descriptor's file (`fchown`; `fchownat` with `AT_EMPTY_PATH` and an empty path, the working directory for `AT_FDCWD`; a descriptor's handle needs `MANAGE`, `-EPERM` without it, and a pipe or socket is `-EBADF`); a successful chown clears a regular file's set-id bits whatever the ids, as Linux; a trailing slash follows a final link even with `AT_SYMLINK_NOFOLLOW`; -1 keeps an id; any other flag in the `int` flags (the register's upper half is not read, as Linux) is `-EINVAL` |
| `chroot` (shell completeness S4) | `process_chroot` on the directory the path names: `PRIV_MOUNT`, search permission, and the working directory moves to the new root (Linux leaves it where it was); all threads that share the caller's directories have the new root; a directory descriptor opened under another root is then `-EACCES` as an `*at` base and to `fchdir` |
| `utimensat` (roadmap M3) | the modification time, `times[1]`: no times or `UTIME_NOW` is now, `UTIME_OMIT` leaves it, a value sets it (the owner's); `times[0]`, the access time, is checked and not kept; a NULL path is the descriptor's own file (`futimens`); `AT_SYMLINK_NOFOLLOW` only |
| `fcntl` | `F_GETFD`/`F_SETFD` read and replace the handle's close-on-exec flag (`FD_CLOEXEC`; 0 before roadmap M3), `F_GETFL` reconstructs the access mode and adds `O_NONBLOCK` when the object is non-blocking, `F_SETFL` sets or clears `O_NONBLOCK` on the object -- a FIFO's open file since the named-pipes unit, per open (other status flags dropped; objects that never block accept silently), `F_DUPFD` via `dup`, `F_DUPFD_CLOEXEC` the same with the flag set, the lock commands ("File locks", below); others `-EINVAL` |
| `ioctl` | On any descriptor: `FIONBIO`, `FIOCLEX`, `FIONCLEX` and `FIOASYNC`, answered before the object is asked (Redis, nginx and Python's `asyncio` make a socket non-blocking with `FIONBIO`, not `fcntl`). On a terminal (the console, `/dev/tty`, a pty's master or slave): `TCGETS`, `TCSETS`/`TCSETSW`/`TCSETSF` (SETSF flushes input) translated through `lx_termios_*` (`OPOST|ONLCR` and `TOSTOP` are real modes since roadmap M4; `c_cflag` reads CS8, CREAD, B38400; `c_cc` carries Linux's default control characters, which are fixed here), `TIOCGWINSZ`/`TIOCSWINSZ` (SIGWINCH on a change), `TIOCSCTTY`, `TIOCNOTTY`, `TIOCGPGRP`/`TIOCSPGRP`, `TIOCGSID`, `FIONREAD` and `TIOCOUTQ` (the calling end's unread input and unread output: on a slave what the master has not read, on a master what the slave has not read; 0 on the console), `TCFLSH` (input and output as the calling end's), `TCSBRK` (tcdrain: on a slave, waits until the master has read its output, as `TCSETSW`/`TCSETSF` do; no break is sent) and `TCXONC` (no flow control); on a pty master `TIOCGPTN`, `TIOCSPTLCK`, `TIOCGPTLCK` -- musl's `posix_openpt`/`grantpt`/`unlockpt`/`ptsname`. `-ENOTTY` for anything else. It answered `-ENOTTY` for every request until the terminal-modes unit, and the cost was not fidelity but correctness: a libc told the console is not a terminal fully buffers its output, so a hosted program's prompt did not appear until something flushed it. This is the only place in the tree where a call's argument type depends on another argument -- a property of Linux's ABI, which this personality imitates, not one the native ABI adopts |

### Processes and identity

`getpid`, `getppid`, `gettid` (= pid), `getuid`, `geteuid`, `getgid`,
`getegid` (credentials), `getpgrp`/`getpgid`/`setpgid`/`setsid`/`getsid`
(the kernel's own, since the signals unit gave it process groups and
sessions; they were stubs answering the pid or 0 before that),
`exit`, `exit_group` (identical: one thread),
`set_tid_address` (stores, returns pid), `set_robust_list` (0),
`wait4(pid, status, options, rusage)` → `process_wait_child` with
`WNOHANG`; the status is encoded: exit `n` → `n << 8`; a kill by `sig`
(native `128 + sig`) → `sig`; a fault (native 139) → `SIGSEGV` (11);
`rusage` carries the collected child's user and system time, its own
waited-for children's included, and 0 for the rest. `fork`, `vfork` and a `clone` without
`CLONE_THREAD`: "fork" below; `execve`: "execve" below. `clone3` →
`-ENOSYS`. `rseq` → `-ENOSYS` (a libc tolerates it);
`sched_getaffinity` answers with the online CPUs (`lx_sched_getaffinity`). `readlink`, `readlinkat`, `symlink` and
`symlinkat` are implemented over `vfs_readlink`/`vfs_symlink` since the
symlink unit, `lstat` is no longer an alias for `stat`, and
`newfstatat` honours `AT_SYMLINK_NOFOLLOW` (`api.md`, "Symbolic
links").

`getrlimit`, `setrlimit` and `prlimit64` (self only; another pid is
`-EPERM`) map `RLIMIT_AS`, `RLIMIT_RSS` (→ `COSMO_RLIMIT_MEM`),
`RLIMIT_NOFILE`, `RLIMIT_NPROC` and `RLIMIT_NICE` (roadmap 1.2 A5) onto the native limits
(`docs/kernel/security/design.md` §2). `RLIMIT_NOFILE` has its two values: a
process starts at 1,024 and may raise that itself up to the maximum. Of the
others the kernel keeps one value per
resource: a read reports `rlim_cur == rlim_max`; a write stores
`rlim_max` (`cur > max` is `-EINVAL`; raising needs privilege, `-EPERM`).
Every other Linux resource reads as infinity and accepts any value
without effect.

### Time and misc

`clock_getres` answers one nanosecond for every clock: each is read from
the CPU's counter, the coarse two too. `clock_gettime(CLOCK_REALTIME | CLOCK_MONOTONIC | *_COARSE | BOOTTIME)`
reads the wall clock or the monotonic clock as named ("Wall clock"
below), `gettimeofday` and `time` the wall clock; `nanosleep` and `clock_nanosleep`
(relative; `TIMER_ABSTIME` against the monotonic clock) → the killable
sleep, and an interrupted one writes the time it did not sleep into
`rem` (roadmap M3: it wrote 0, and BusyBox `sleep`, which sleeps again
for the remainder, ended early after `^Z` and `fg`). A relative one that a
stop interrupted records its end in `thread.syscall_resume` and has the core
restart it as Linux's `restart_syscall` (219 on x86-64, 128 on AArch64),
which `lx_unknown` hands to `lx_restart_syscall` and which sleeps only to
that end: restarted as itself, it slept its whole request again (LX-3). A
handler's `rt_sigreturn` clears the record, so `restart_syscall` then
returns `-EINTR`, as Linux's; `getrandom` → `random_get_bytes` after waiting for a seeded pool, with Linux's `GRND_NONBLOCK`/`GRND_INSECURE`/`GRND_RANDOM` semantics (docs/kernel/security/design.md §6); `uname` fills
`struct utsname` (six 65-byte fields: `Linux`, the uts name, `6.0.0-cosmo`,
the build id, `x86_64`, `(none)`); `sethostname` sets the uts name under
`PRIV_SYS_ADMIN`, as the native call does (shell completeness S1:
BusyBox's `hostname`); `sysinfo` is translated (`lx_sysinfo`, the sysinfo unit).

### Open flags on AArch64 (roadmap M3)

arm64 numbers three open flags differently from x86-64 (Linux's
`arch/arm64/include/uapi/asm/fcntl.h`): `O_DIRECTORY` 040000,
`O_NOFOLLOW` 0100000, `O_LARGEFILE` 0400000 (x86-64: 0200000, 0400000,
0100000). `linux_abi.h` used the x86 values on both, so musl's `opendir`
on AArch64 passed a flag the door did not know and got `-EINVAL`; BusyBox
`ls` and `find` found the first. `lxtest` opens a directory with Linux's
literal number for the architecture.

### Sockets

`socket` (`AF_INET` 2, `AF_INET6` 10, `SOCK_STREAM` 1 | `SOCK_DGRAM` 2,
`AF_NETLINK` 16 with `NETLINK_ROUTE`, below;
`SOCK_NONBLOCK` makes the socket non-blocking, `SOCK_CLOEXEC` marks the
handle close-on-exec, as `accept4`'s and `socketpair`'s do and
`MSG_CMSG_CLOEXEC` does for handles received in a message), `bind`, `connect` (`-EINPROGRESS`/`-EALREADY` on a
non-blocking socket), `listen`, `accept`, `accept4` (`SOCK_NONBLOCK` on
the accepted socket; `-EAGAIN` from a non-blocking listener), `sendto`,
`recvfrom` (`-EAGAIN` when a non-blocking socket would wait), `shutdown`,
`getsockname`, `getpeername` translate Linux `sockaddr_in` (family,
port in network order, 4-byte address) and `sockaddr_in6` (family, port,
flowinfo, 16-byte address, scope) to `struct netaddr` and back (output
length honoured, full size reported). `setsockopt` and `getsockopt`
take the native `SYS_setsockopt`'s options with the same numbers
(`ksock_setopt`: `SO_REUSEADDR`, `SO_KEEPALIVE`, `SO_LINGER`,
`SO_RCVTIMEO` and `SO_SNDTIMEO` on any socket, `SO_BROADCAST`, `SO_SNDBUF`, `SO_RCVBUF`, `TCP_NODELAY`, `TCP_CORK`, the keepalive timings,
`IPV6_V6ONLY`, `SO_REUSEPORT`, a datagram socket's `SO_REUSEADDR`,
`IP_TTL`, `IP_TOS`, `IPV6_UNICAST_HOPS`, `IPV6_TCLASS`, and `IP_MULTICAST_IF`
by an address, not by an interface's number alone) and
refuse the rest with `-ENOPROTOOPT`; an IPv6 socket starts with
`IPV6_V6ONLY` 0 here, as on Linux, and the native ABI's with 1;
`epoll_*` are built since the epoll unit (`docs/kernel/io/design.md`), as are `poll`, `ppoll`, `select` and `pselect6`; `sendmsg`/`recvmsg`/`socketpair`
are built since the unix-sockets unit (with `AF_UNIX` and `SCM_RIGHTS`).
`getsockopt(SO_PEERCRED)` answers on a connected unix stream socket.
IPv4's options are taken and given as one byte too, as on Linux.

`AF_NETLINK` with `NETLINK_ROUTE` is how `ip`, Go's `net` package and
`getifaddrs` learn of interfaces, addresses and routes, and how `ip` changes them
(LX-7). The messages and what each does are in the
[network design](../../kernel-services/network/design.md), "Netlink". Options of
`SOL_NETLINK`: a group joined and left, `NETLINK_CAP_ACK`, `NETLINK_NO_ENOBUFS`;
`NETLINK_EXT_ACK` is taken and no such words are sent, and
`NETLINK_GET_STRICT_CHK` is `-ENOPROTOOPT`, so programs filter dumps themselves.
There are no other netlink protocols: `udev`'s events, the audit's and netfilter's
are `-EPROTONOSUPPORT`.

What a program asks of one call reaches the socket since the linux-sockets
unit (`docs/kernel-services/network/api.md`, `ksock_recv`). `MSG_PEEK`,
`MSG_DONTWAIT` and a datagram's `MSG_TRUNC` are the kernel's; `MSG_WAITALL`
and a stream's `MSG_TRUNC` are this layer's, a loop and a copy left out.
Until then an inet socket's receive took the bytes it was asked to look at,
and waited when it was asked not to.

### File locks (`lxlock.cee`)

Linux has three kinds of advisory lock, and all are the VFS's
(`docs/kernel-services/vfs/design.md`, "File locks"): this layer reads the
record, resolves its bytes and names the owner.

| Kind | Calls | Owner | Ends |
|---|---|---|---|
| POSIX record locks | `F_SETLK`, `F_SETLKW`, `F_GETLK` | the process, named by its handle table's address: threads share it, `exec` keeps it, a fork's child has its own and starts with none | an unlock, or the process's first close of any descriptor of the file |
| open-file-description locks | `F_OFD_*` | the open file | an unlock, or the open file's last close |
| `flock` | `flock` | the open file | the same |

The first two meet each other on the same bytes. `flock`'s is on the
whole file and meets only other `flock`s, as on Linux. A `flock` that asks
for another kind than it holds gives the old one up before it waits or
fails (flock(2), "converting a lock"): two sharers that both ask for
the exclusive lock would otherwise wait for each other.

- **Close.** `handle_close` hands the object's `flush` its table, and a
  file's flush ends that owner's record locks on the file. A lock taken
  while another thread closes the descriptor would miss that, so
  `lx_fcntl_lock` looks the descriptor up again afterwards and gives the
  lock back with `-EBADF` when it names another object, as Linux's
  `fcntl_setlk` does.
- **Waiting** ends with `-EINTR` at a signal, which is how `flock -w` and
  a program with an alarm keep to a time limit.
- **Rights.** A shared record lock wants a descriptor open for reading and
  an exclusive one a descriptor open for writing (`-EBADF`); `flock` wants
  neither, and takes a directory's descriptor.
- **Not built:** `EDEADLK` for processes that wait for each other
  (LX-33), and locks on a descriptor that is no file (`-EINVAL`).

### Copies and sizes (`lxcopy.cee`)

`sendfile` and `copy_file_range` read the source with `file_pread` into the
syscall layer's bounce (64 KiB) and hand each piece to the target: the
object's `write` for `sendfile`, so a socket, a pipe and a terminal do, and
`file_pwrite` for `copy_file_range`. Nothing is shared or spliced; what the
calls save a program is its own buffer and half the system calls. A write
that takes less than it was given ends the copy with what went. An offset
the program names is read first and written back after, and the file's
position is then not touched.

`copy_file_range` within one file refuses ranges that meet (`-EINVAL`), and
bounds the count by what the source has left first, so a count of "all of
it" is no overlap by itself.

`fallocate` keeps no promise it cannot: cosmofs writes every block to a
fresh place, so blocks set aside for a file would not be the ones a later
write uses. What it does is what callers use it for: the file is at least
that long afterwards (`vfs_grow`, never shorter), and a disk without the
room says `-ENOSPC` now. `FALLOC_FL_PUNCH_HOLE` and
`FALLOC_FL_ZERO_RANGE` write zeros: the bytes read as Linux's would, and the
space is not given back (LX-35). In a file that is only in memory (a memfd,
one on a tmpfs) the whole pages of the range are given back (`vfs_punch`),
which a terminal does with the lines that scrolled away. Collapsing and inserting ranges are
`-EOPNOTSUPP`, which programs take for a filesystem without them.

`fadvise64`, `readahead` and `sync_file_range` check what they are given and
do no more (the last, a whole `fsync`).

### Smaller calls (`lxmore.cee`, `lxident.cee`, `sigcalls.cee`)

`lx_more` takes the calls the C table has no line for, by number, from
`lx_unknown`.

- **Scheduling policies.** There is one, so `SCHED_OTHER`, `SCHED_BATCH` and
  `SCHED_IDLE` are accepted at priority 0 and read back as `SCHED_OTHER`; a
  real-time policy is `-EPERM`, what Linux answers a process without the
  privilege, and programs go on without it.
- **Capabilities.** The kernel has six privileges, each made of Linux's
  capabilities (`docs/kernel/security/design.md` §1). `capget` shows what is
  left of them, `capset` gives up the rest for good and refuses one that is
  not there (`-EPERM`). `PR_CAPBSET_DROP` keeps one from the next program
  that the process starts. There is no inheritable or ambient set, and
  `PR_SET_KEEPCAPS` says yes and changes nothing: no id but 0 holds any. The
  process's threads share the sets, where Linux has them for each thread.
- **`O_PATH`** names a file without opening it: only the way to it has to be
  allowed, and a link itself is named with `O_NOFOLLOW`. The descriptor is
  taken where a call wants a file and not its content: as the directory of
  an `*at` call, by `fstat`, by the calls with `AT_EMPTY_PATH`, by
  `readlinkat` with an empty path, by `execveat`, and through
  `/proc/self/fd`. Every other call says `-EBADF`, `ioctl` and `epoll_ctl`
  among them, and `poll` says `POLLNVAL` (`lx_object_of`): a driver, or a
  FIFO, knows an open file by what its open left with it, and nobody asked
  whether the caller may open this one. A pipe has no node that could be named,
  so `/proc/self/fd/N` of one with `O_PATH` is `-ENXIO`, where Linux names it.
- **`execveat`** runs the program that a path names from a directory, or an
  open or named file itself. A script's interpreter is given `/dev/fd/N`; one
  behind a descriptor that `exec` closes is `-ENOENT`, as on Linux.
- **Orphans.** `PR_SET_CHILD_SUBREAPER` makes a process the one that takes in
  its descendants' orphans, within its domain, in place of init.
  `PR_SET_PDEATHSIG` has a signal sent when the parent process ends (on
  Linux, when the thread that made it does), until the effective ids change.
  Neither passes to a child.
- **`/proc/PID/exe`** leads to the running file itself, also when its name is
  gone or lies on a mount that the reader does not see.
- **Swap** (`lxswap.cee`, [memory design](../../kernel/memory/design.md) §10):
  `swapon` and `swapoff` take a disk or a partition by its name in `/dev`, as
  `mount` does. A file is `-EINVAL`: the filesystem gives every write a new
  place. A priority is accepted, and disks are used in the order they came.
- **`mlock` and its kin** check the range. A process with `PRIV_PROC` keeps all of
  its memory from then until `munlockall`, whatever range it named; another is told
  yes, and its memory may go to the disk, encrypted, where Linux would refuse it
  past `RLIMIT_MEMLOCK`.
- **Extended attributes** are kept by no filesystem here but one,
  `trusted.overlay.opaque` on a directory, `y`: what an overlay goes by
  (`lxattr.cee`, `vfs_set_opaque`), and how a container tool stores that an
  image's layer replaces a directory. It takes `CAP_SYS_ADMIN`; without, it is
  not listed and not there. Any other is `-EOPNOTSUPP`, which `ls`, `cp` and
  `tar` take in their stride.
- **Device 0:0** made by `mknod` is an overlay's mark for a name that is gone
  (a whiteout, `vfs_whiteout`), and `stat` and a listing show such a mark as that
  device.
- **`memfd_create`** takes `MFD_ALLOW_SEALING`, `MFD_EXEC` and
  `MFD_NOEXEC_SEAL`; huge pages are `-EINVAL`. `F_ADD_SEALS` promises that the
  file will not shrink, grow, be written, or become or stop being a program,
  and nothing takes a seal back. The seals are bits of the vnode's flags, set
  under its lock and its page cache's (`vfs_add_seals`). `F_SEAL_WRITE` is
  `-EBUSY` while a shared mapping could still write; a mapping made after it
  never can. `F_SEAL_FUTURE_WRITE` stops the owner's `write` too, where Linux
  does the same. A container's starter keeps a sealed copy of itself this way.
- **`waitid`** is `process_wait_child` with what the caller did not ask for
  left out (`PROCESS_WAIT_NOEXIT`) and, for `WNOWAIT`, nothing collected
  (`PROCESS_WAIT_KEEP`). The core gives back the child's real uid with its
  pid, for `si_uid`.
- **`rt_sigtimedwait`** takes a pending signal of its set as a signalfd does,
  and otherwise waits for one until its time is out: one end for the whole
  call, however often another thread takes the signal first.
- **`preadv`, `pwritev` and their second forms** hold one file through the
  whole vector and its sync, so a descriptor closed and used again meanwhile
  splits no call in two. `sendfile` and `copy_file_range` without an offset
  read the file's position at the start and set it at the end; two at once on
  one open file may copy the same bytes, as on Linux, which takes no lock
  there either (and a lock held while a slow socket takes the bytes would stop
  every other reader of the file).
- **`prctl(PR_SET_NAME)`** names the calling thread, and the process too when
  that is its first thread: what `/proc` and `ps` show.
- **`prctl(PR_SET_SPECULATION_CTRL)`** and `PR_GET_SPECULATION_CTRL` are the
  thread's, for store bypass and for branch targets
  ([speculation](../../kernel/security/speculation.md), "What a program may
  ask"). On AArch64 the second is `-ENODEV`, as on Linux; where Linux starts a
  program with store bypass on, it is off here until asked for.
- **`madvise(MADV_DONTNEED)`** on private anonymous memory takes the pages
  out of the tables and gives them back, 32 at a time under the space's
  lock; the next touch finds zeros. Allocators (jemalloc, Go's) count on
  that instead of clearing memory themselves. The mappings are not touched,
  so an `mprotect` or `munmap` by another thread meanwhile stands. Other
  advice changes nothing.
- **`faccessat` and `access`** check the permission bits against the real user
  and group, `AT_EACCESS` against the effective ones. They answered 0 for any
  name that resolved.

### A descriptor by its name (`lxio.cee`)

A shell hands a program `<(command)` as `/dev/fd/63`, and scripts write to
`/dev/stderr`. The link in `/proc/self/fd` names a terminal or a directory
by a path, and the walk takes it. What has no path is opened by `openOwn`,
as Linux opens it: a regular file or a memory file again, from its start and
with its permissions checked, its name gone or not (`vfs_reopen`); a pipe by
the end the descriptor has, which must allow what is asked (`-EACCES`); a
socket is `-ENXIO`. The name must be there: in a root without `/dev` it is
not. Another process's `/proc/<pid>/fd` is walked as text only.

### A directory that is only passed through (`O_PATH`)

A program that follows no symbolic link opens each directory on the way by
itself, with `O_PATH` or musl's `O_SEARCH`, which is the same bit.
`openFlags` makes it `COSMO_O_PATH`, a flag of the kernel's own that the native
`open` refuses. Then, as on Linux:

- Opening one asks for no permission on the directory itself, only for search
  on those before it. What goes through it is checked there.
- So nothing may read through it: `read` and `getdents64` are `-EBADF`, in the
  VFS (`file_pread`, `file_readdir_as`), whoever holds the handle. Opened again
  as `"."`, it is read if its permissions allow.
- The calls on the descriptor itself are `-EBADF` too (`lx_file_of`,
  `lx_file_of_manage`, `flock`). The `*at` calls, `fchdir`, `fstat`, `dup` and
  `fcntl` take it, and `F_GETFL` says `O_PATH`.
- What else is asked with it does not count, `O_CREAT` and the access mode
  among them. inotify does not tell of it.

Without `O_DIRECTORY` it names a file, a device or a link in the same way
("**`O_PATH`**" above).

### Interface ioctls (`netioctl.cee`; shell completeness S1)

BusyBox's `ifconfig` asks about interfaces through netdevice(7)'s
`SIOCGIF*` requests on any socket and configures them through `SIOCSIF*`;
`route` and `arp` use `SIOCGIFINDEX` and `SIOCGIFHWADDR`. `lx_ioctl`
hands a request on a socket to `lx_ioctl_net`. Every getter translates
the network stack's `netif_info` (`netif_info_by_name`, by index for
`SIOCGIFNAME`, `netif_list` for `SIOCGIFCONF`), the same copy `/proc/net`
and netctl show (the network invariants' N32), so `ifconfig` and `ip`
cannot disagree. `RUNNING` follows `UP`: no driver here reports a carrier
of its own. A broadcast address is not stored; it is the address's
(`addr | ~mask`), and `lo` has none.

The setters are `PRIV_NET`'s, as netctl's configuration is (roadmap M5),
and the privilege is checked before the interface is looked up, as Linux
checks `CAP_NET_ADMIN`. `SIOCSIFFLAGS` changes `UP` alone -- `netif_set_up`,
which flushes the interface's neighbours on the way down and kicks its
DHCP client on the way up -- and refuses a request to change any other
flag rather than pretend to honour it. `SIOCSIFADDR` and
`SIOCSIFNETMASK` call `netif_set_ipv4`, as the DHCP client does: a new
address takes its class's mask, as Linux gives it, and keeps the gateway
while the gateway is still on the link; a change drops the interface's
neighbours, as the DHCP client's does. A hand-set address on an
interface the DHCP client manages lasts until the lease changes.

`SIOCSIFMTU` calls `netif_set_mtu`: 576 bytes at least and the device's own
MTU at most, `-EINVAL` outside that. One setter exists only to answer:
`SIOCSIFHWADDR` takes the address the interface has and refuses any other
with `-EOPNOTSUPP`, since the address a NIC filters on is the device's, and
the link-local address is derived from it at registration (NET-9).

`route` and `arp` (NET-12) use `SIOCADDRT`, `SIOCDELRT`, `SIOCSARP`,
`SIOCDARP` and `SIOCGARP` on any IPv4 socket. `struct rtentry` gives a
destination, a mask (a host route has none), a gateway and a device name;
the metric, MTU, window and `RTF_REJECT` are not kept: a reject route is
`-EOPNOTSUPP`, the others are ignored. `struct arpreq` names a neighbour
of an Ethernet interface: `ATF_PERM` makes it stay, and proxy ARP (`ATF_PUBL`) is `-EOPNOTSUPP`. The setters
are `PRIV_NET`'s; `SIOCGARP` is anyone's. The table is the stack's
(`docs/kernel-services/network/design.md`, "Routes added by hand").

## Stage 2 (audit milestone 10)

Finding #30 and §12.3–12.6 of the audit. The kernel side (threads, the
signal core, `arch_user_regs`, the full-restore exit, the wall clock) is
`docs/kernel/process/design.md` §11; this section is the personality's
part, and the AArch64 table.

### Signals

`rt_sigaction` stores into the shared `struct sigaction_k` table (Linux's
`struct k_sigaction` has the same four words); `rt_sigprocmask`,
`sigaltstack`, `sigpending`, `rt_sigsuspend` and `pause` work on the
calling thread's sets; `kill(pid, sig)` is `signal_send(process)` after
the credential check, `tgkill(tgid, tid, sig)` is `signal_send_thread`
on the thread whose Linux tid matches (`-ESRCH` otherwise, `-EINVAL` when
`tgid` is not the process). Signal 0 probes. `SIGKILL` and `SIGSTOP`
refuse `rt_sigaction` as before.

`signal_setup_frame` builds Linux's `rt_sigframe` on the interrupted
stack (or the alternate stack with `SA_ONSTACK`), 16-byte aligned:

- **x86-64**: `pretcode` (the `SA_RESTORER` address; a handler without
  `SA_RESTORER` gets `SIGSEGV`, as on Linux), `struct ucontext` (`uc_flags`,
  `uc_link` 0, `uc_stack`, `mcontext` with the 23 `gregs` in Linux's
  order, `fpstate` pointing at the frame's 512-byte FXSAVE image,
  `uc_sigmask` = the mask before the handler), `siginfo` (128 bytes:
  `si_signo`, `si_errno` 0, `si_code` `SI_USER`/`SI_TKILL`/`SEGV_MAPERR`,
  `si_pid`/`si_uid` of the sender or `si_addr` of a fault), the FXSAVE
  image. Entry: `rdi` = sig, `rsi` = &siginfo, `rdx` = &ucontext, `rip` =
  handler, `rsp` = &pretcode, `rax` = 0 (an interrupted call's restart is
  arranged before the frame is pushed: `rax` = nr, `rdi` = the first
  argument, `rip` -= 2). The FXSAVE image is the thread's live vector
  state saved into the frame; `rt_sigreturn` loads it back through a
  kernel-built XSAVE header that names only the x87 and SSE components
  (a value the CPU cannot refuse), so AVX registers above the SSE
  halves do not survive a handler (a recorded gap: Linux saves the
  extended area too).
- **AArch64**: `siginfo`, then `struct ucontext` (`uc_flags`, `uc_link`,
  `uc_stack`, `uc_sigmask`, `mcontext`: `fault_address`, `regs[31]`, `sp`,
  `pc`, `pstate`, a reserved area holding a list of records: an
  `fpsimd_context` (magic `0x46508001`, 528 bytes: `fpsr`, `fpcr` and
  `Q0`-`Q31`), then an `esr_context` (syndrome 0: the fault's ESR is not
  carried yet), then the terminator). Entry: `x0`,
  `x1`, `x2` as above, `pc` = handler, `sp` = the frame, `lr` = the
  restorer: `SA_RESTORER` when set, else the kernel's trampoline (below).
  Restart: `x8` = nr, `x0` = the first argument, `pc` -= 4.

`rt_sigreturn` reads the `ucontext` back (x86-64: `rsp` points at it
after the restorer's `ret` popped `pretcode`; AArch64: `sp` points at the
frame record below the `rt_sigframe`), walks the AArch64 reserved area's
records rather than assuming their order and restores the vector
registers from the `fpsimd_context` if one is there, loads the FXSAVE image when the
frame names one, and hands the register set to the core's
`signal_return`: `cs` and `ss` are the user selectors whatever the frame
says, `rflags` keeps only the user-changeable bits, a non-canonical `rip`
becomes 0 (the SYSRET guard, `docs/kernel/process/design.md` §11), the
mask is set and the full-restore exit requested. A frame that cannot be
read is a `SIGSEGV` on the thread, delivered at this call's exit. The
handler entry clears `DF`, `TF` and `RF`; `uc_stack` describes the
*interrupted* context's relation to the alternate stack (Linux's
`sas_ss_flags(sp)`: `SS_DISABLE` with none configured, 0 when the
handler was moved onto it, `SS_ONSTACK` when already on it).

**The signal trampoline.** An AArch64 Linux process gets one read-only,
executable page holding `mov x8, #139; svc #0`, through which a handler
installed without `SA_RESTORER` returns (Linux's arm64 counterpart is the
vDSO's sigreturn). It is at a random page of the mmap range, drawn at
every exec (the first free page at or above `USER_MMAP_BASE` plus up to
2^`ASLR_MMAP_BITS` pages) and kept by fork, recorded in the process's
Linux state (`linux_sigtramp_map`, `linux_sigtramp_addr`); a
`VM_REGION_ANON` region named `sigtramp`, populated at process creation.
An x86-64 process has none: a frame needs `SA_RESTORER`, which Linux
requires too, and a handler without one is `SIGSEGV`. Until SEC-4
(2026-10-27) every Linux process had the page at the fixed
`0x7FFFFFFF1000`, a known executable address in an otherwise randomised
layout.

Default dispositions follow Linux: the stop signals stop the process
(since the job-control unit; they were ignored before it), `SIGCONT`
continues one, and `SIGKILL`/`SIGTERM`/`SIGINT` and the rest terminate
with `128 + sig`, the status `wait4` encodes as a termination by
signal.

### Threads: `clone`

`clone(flags, stack, ptid, ctid, tls)` (x86-64 argument order; AArch64
swaps `tls` and `ctid`) is accepted only with `CLONE_VM | CLONE_THREAD |
CLONE_SIGHAND` (musl's `pthread_create` set: plus `CLONE_FS`,
`CLONE_FILES`, `CLONE_SYSVSEM`, `CLONE_SETTLS`, `CLONE_PARENT_SETTID`,
`CLONE_CHILD_CLEARTID`, `CLONE_DETACHED`); without `CLONE_THREAD` it is a
fork (below), and `clone3` is `-ENOSYS`. The child is `process_add_thread`
with the caller's frame (result 0, `rsp`/`sp` = `stack`, `fs`/`tpidr_el0`
= `tls`), `*ptid` and `*ctid` written as the flags ask, `clear_child_tid`
recorded on the thread. `set_tid_address` stores it too and returns the
Linux tid; `gettid` returns it; `exit` ends the calling thread only
unless it is the last (`exit_group` ends the process). `futex` gains
`FUTEX_REQUEUE` and `FUTEX_CMP_REQUEUE` (waiters move from one word to
another under both buckets' locks, lower address first with the second
annotated nested for lockdep; a waiter leaves whichever list it is on
when it wakes; `CMP` checks the first word first, `-EAGAIN`, and the
check is atomic against the bucket's other operations: the bucket's
`queue_seq` is noted, the word compared unlocked, and the act happens
under the locks only if the sequence is unchanged, else the compare is
redone — the same shape as `futex_wait`'s compare-then-enqueue; both
operations return woken + requeued as the Linux kernel does; a word
requeued onto itself is counted in place, never moved — the native thread
door unit found the move walking the list without bound),
`FUTEX_WAIT_BITSET` and
`FUTEX_WAKE_BITSET` with the all-ones set only (`-ENOSYS` for a real
bitset; an absolute timeout on the named clock, already-past deadlines
answer `-ETIMEDOUT` after the value check), and honours
`FUTEX_CLOCK_REALTIME` (`-ENOSYS` with plain `WAIT`, as Linux).
`sched_getaffinity` reports the online CPUs in 8 bytes (`-EINVAL` for a
shorter set, `-ESRCH` for an unknown pid); `sched_setaffinity` accepts
and ignores. `tkill(tid, sig)` finds the thread in the caller's process
(or another process's main thread by pid). A clone with `CLONE_THREAD`
but without `CLONE_SIGHAND` or `CLONE_VM`, or with a flag outside the
set, is `-EINVAL`. A thread's FPU state is the reset state (a recorded
deviation; a fork child's is its parent's).

### fork, vfork and a fork-like clone (roadmap M3)

`fork` (x86-64 only), `vfork` (x86-64 only) and `clone` without
`CLONE_THREAD` meet in `lx_fork_common`, which calls `process_fork`
(`docs/kernel/process/design.md`, "fork"). Accepted flags: `CLONE_VM`
only together with `CLONE_VFORK` (the child borrows the space and the
caller waits until it execs or exits; `CLONE_VM` alone across processes
is `-EINVAL`), `CLONE_VFORK` alone (a fork whose caller waits the same
way), `CLONE_SETTLS`, `CLONE_PARENT_SETTID` (the pid, in the caller's
memory, after the child exists), `CLONE_CHILD_SETTID` (written in the
child's memory before its first instruction), `CLONE_CHILD_CLEARTID`. Any
other flag is `-EINVAL`, and so is an exit signal other than `SIGCHLD`
(17): a child that exits sends its parent `SIGCHLD` and `wait4` reaps it
without `__WCLONE`. `fork` is `clone(SIGCHLD)`; `vfork` is
`clone(CLONE_VM|CLONE_VFORK|SIGCHLD)`. A new stack (`newsp`) is honoured
as for a thread, which is how musl's `posix_spawn` runs its vfork child.

The personality's fork hook (`linux_process_fork`) gives the child its
own `struct linux_state`: the break where the parent's is, and a record
per SysV shm attach with the attach's tag, each counted on its segment
(`shm_attach_dup`), so the child's `shmdt` removes exactly its copy of
the mapping and its exit detaches. A vfork child records none: the
attaches belong to the space it borrows.

### execve (roadmap M3)

`execve(path, argv, envp)` is `process_execve`
(`docs/kernel/process/design.md`, "exec"), the operation the native door
offers as `SYS_exec`. The path, argv and envp are copied in first (at
most 1024 strings and 32 KiB, `-E2BIG`; a bad pointer `-EFAULT` -- Linux
opens the file before copying the strings, so a bad argv with a missing
file is `-ENOENT` there and `-EFAULT` here). A `#!` file runs its
interpreter with at most one argument (the rest of the first line,
trimmed), the script's path, then `argv[1..]`; four levels deep is
`-ELOOP`; a file that is neither ELF nor a script is `-ENOEXEC`, which a
shell takes as "run it yourself"; no execute permission `-EACCES`. Every
failure leaves the caller as it was. After the point of no return the
calling thread is the only one, its tid is the pid, its thread pointer
0, its FP/SIMD state the reset state; handles marked close-on-exec are
closed; caught signals return to `SIG_DFL`, ignored ones stay ignored,
the mask and pending signals stay; the personality is the new image's
(a native program may exec a Linux one and the reverse). The Linux
personality's exec hook (`linux_process_exec`) detaches the old SysV shm
attach records, starts a new break after the new image and maps the
signal trampoline in the new space. A vfork parent is released here.

**This door was wider than the native one** -- the one place the
personality was a superset rather than a translation -- until the audit
unit "native threads and a futex"
(`docs/audit/next-subsystem-threads.md`, `docs/kernel/process/design.md`
§12) gave native programs five system calls over exactly the mechanism
this section describes: `process_add_thread`, the two-phase start,
`clear_child_tid` and the futex. Two things here changed with it. `lx_tid`
is `thread.user_tid`, the id **both** doors show, so a Linux `tgkill` and
a native `thread_self` cannot disagree about a thread. And the
`clear_child_tid` zero-and-wake is no longer this personality's: it was
`linux_thread_exit`, registered as a `thread_exit` hook, and it is now
`thread_clear_tid` in `process_thread_exit`, because both doors set the
field and the work is the field's contract. The hook and the function are
gone; nothing else about `clone` or `set_tid_address` changes.

### Dynamic executables

`elf_validate` accepts `ET_DYN` (`info->is_dyn`; segment addresses are
relative and the caller chooses the load bias) and records `PT_INTERP`
(`info->interp`, a path of at most 255 bytes inside the file). `spawn`
loads a PIE at a random page bias in `[USER_PIE_BASE, + 2^40)`
(`0x555500000000`; ASLR, roadmap M5) and, when the image
names an interpreter, reads that file too (through the caller's path
lookup and `VFS_MAY_EXEC` check, `ET_DYN` or `ET_EXEC`), loads it at the
first free range at or above the space's random mmap base and
starts the process at the interpreter's entry with `AT_BASE` = its bias,
`AT_ENTRY` = the program's entry, `AT_PHDR`/`AT_PHNUM` = the program's
table, `AT_EXECFN` = the path and `AT_PLATFORM` = the machine string.
An interpreter that is missing is the lookup's `-ENOENT`, before
anything of the caller changes. Since roadmap 1.1 P4 the interpreter is
musl's dynamic linker, `/lib/ld-musl-$ARCH.so.1` (a link to
`/lib/libc.so`, which is the linker too): the kernel maps it as Linux
does, and it maps the program's libraries itself through `mmap` --
`MAP_PRIVATE` file mappings over a reservation with `MAP_FIXED`, then
`mprotect` of the RELRO range to read-only, the TLS pointer through
`arch_prctl(ARCH_SET_FS)` (x86-64) or `TPIDR_EL0` (AArch64), as for
static programs. Libraries land among the mappings above the random
mmap base, so their addresses move with it from one run to the next.
The stand-in interpreter that ran before (`lxinterp`, which applied
`RELATIVE` relocations only) is gone. A library with text relocations
asks for a writable and executable text, and gets it by turns ("Writable and
executable memory" below). musl tells two
libraries apart by `st_dev` and `st_ino`, so `stat` reports the
mount's id as the device (`makedev(0, id)`, the native `cosmo_stat.dev`),
not 0: an inode number is unique within one filesystem only.

#### The auxiliary vector

`linux_auxv`, after envp's NULL, in this order (room for 32 pairs,
`PERSONALITY_AUXV_WORDS`; every pair fits, the null one last):

| Entry | Value |
|---|---|
| `AT_PHDR`, `AT_PHENT`, `AT_PHNUM` | the executable's program headers (biased), 56, their number |
| `AT_PAGESZ` | 4096 |
| `AT_BASE` | the interpreter's bias, 0 without one |
| `AT_ENTRY` | the executable's entry (biased) |
| `AT_RANDOM` | 16 random bytes on the stack |
| `AT_EXECFN` | the path the caller passed to `execve` |
| `AT_PLATFORM` | `x86_64` or `aarch64` |
| `AT_UID`, `AT_EUID`, `AT_GID`, `AT_EGID` | the credentials' real and effective ids |
| `AT_SECURE` | 1 when the effective uid or gid is not the real one, as Linux decides for an exec that changes no credentials (setuid bits are ignored here); musl then ignores `LD_LIBRARY_PATH` and `LD_PRELOAD`. The ids are read once under the process lock while the image is built (`personality_auxv_args`), and again once the exec is alone; an exec whose ids a sibling thread changed in between ends the process, as Linux ends one that fails after `de_thread` |
| `AT_HWCAP`, `AT_HWCAP2` | `arch_user_hwcap()`/`arch_user_hwcap2()`, the intersection over every CPU brought up (a process may run on any of them; `arch_user_hwcap_note_cpu` on each as it starts): x86-64 `CPUID.1:EDX` and 0 (`CR4.FSGSBASE` is off); AArch64 the `HWCAP_`/`HWCAP2_` bits of the ID registers, decoded as Linux's `arm64_elf_hwcaps`, for the features usable at EL0 without the kernel's help (not SVE, SME, pointer authentication, BTI, MTE, SSBS, the MRS emulation, the event stream or `DC CVAP`) |
| `AT_CLKTCK` | 100 |

No `AT_SYSINFO_EHDR` (there is no vDSO) and no `AT_FLAGS`. The native
personality's vector (`native_auxv`) is unchanged, and native programs
stay static in 1.1: the interpreter path is the same code, but no native
program names one.
`mmap` with a file maps a `VM_REGION_FILE` region over the file's page
cache (the file-regions unit, `docs/kernel/memory/design.md` §7): the
pages are demand-paged, `MAP_SHARED` maps the cache's own frames so a
write through the mapping is a write to the file and is seen by
`read()` and every other mapping, and `MAP_PRIVATE` is copy-on-write --
a page written through the mapping becomes the mapping's own, and a
page not yet written still shows a later `write()` to the file, which is
what POSIX leaves unspecified and what the linker's binaries were built
for. The eager copy this used to make (`fill_from_file`: `file_pread`
through a bounce buffer into a fresh anonymous region) is gone, and with
it the snapshot: the interpreter's text and data are demand-paged
copy-on-write mappings of the same files. `MAP_SHARED | PROT_WRITE`
needs the file opened for writing through a handle with the WRITE right
(`-EACCES` otherwise); a mapping of anything but a regular file is
`-ENODEV`; offsets must be page aligned (`-EINVAL`). A shared mapping of
a file opened read-only cannot later be `mprotect`ed writable
(`-EACCES`). Touching a page past the end of the file is `SIGBUS`.
`msync` (26 / 227) is the native `vm_user_msync` with Linux's flags.

### `poll` and `ppoll`

Both translate `struct pollfd` to the kernel's `io_poll`
(`docs/kernel/io/design.md`, "Polling"): `POLLIN` ↔ `COSMO_IO_READABLE`,
`POLLOUT` ↔ `WRITABLE`, `POLLHUP` ↔ `HANGUP`, `POLLERR` ↔ `ERROR`;
`POLLNVAL` for a handle that is not an I/O object, a negative `fd` is
skipped, the timeout is milliseconds (`-1` for ever) or a timespec.
`ppoll`'s temporary mask is applied around the wait. The old mask is back
when the call returns, whether or not a signal ended the wait (LX-31): the
return path (`kernel/syscall/syscall.cee`) puts it back when no signal is
pending, as `signal_deliver` does when one is.

### `select` and `pselect6`

(The device-readiness unit.) Three `fd_set`s of `nfds` bits (1024 at
most, `-EINVAL` above; only the words `nfds` covers are read and
written) become one `io_pollfd` per fd that has a read or write bit,
resolved as `poll` resolves handles except that a bit for a closed fd is
`-EBADF`, as Linux answers; `io_poll` waits; the sets are rewritten with
Linux's own membership -- readable is `POLLIN|POLLHUP|POLLERR`, writable
`POLLOUT|POLLERR` -- and the result is the number of bits set. **The
except set is polled for nothing and always comes back clear**: Linux's
except set is `POLLPRI`, priority data, and no object in this tree
reports a priority event (there is no urgent-data path; `COSMO_IO_ERROR`
is `POLLERR`, which `select` never puts in the except set). `pselect6`'s
sixth argument is the pair `{ const sigset_t *, size_t }` (size 8, or
`-EINVAL`), applied and restored as `ppoll`'s mask; neither call writes
the time left back into the timeout it was given (Linux's raw `select`
and `pselect6` both do; POSIX leaves it unspecified and musl's wrappers
do not rely on it -- a documented deviation); `select` (x86-64 only,
23) takes a timeval, clamped as the timespec is (beyond 2^62 ns is
"never", so a huge wait cannot wrap into a short one). An fd in the
except set alone is checked for existence and not polled (its HANGUP or
ERROR would otherwise end the wait with 0 bits, a timeout that never
waited). `epoll` stays stage 3.

### Wall clock

`CLOCK_REALTIME` and `CLOCK_REALTIME_COARSE` read `clock_realtime_ns()`;
`gettimeofday` and `time` too; `MONOTONIC`, `MONOTONIC_RAW`,
`MONOTONIC_COARSE` and `BOOTTIME` stay the monotonic clock.
`clock_nanosleep(TIMER_ABSTIME)` subtracts the named clock's now.

Shell completeness S5 sets it: `clock_settime(CLOCK_REALTIME)` and
`settimeofday` (whose time zone is checked, `-EINVAL` beyond 15 hours,
and kept nowhere) call `clock_set_realtime_ns` after Linux's checks in
Linux's order -- a valid time (`-EINVAL` for a negative second, an
out-of-range fraction, or any other clock), then the privilege
(`PRIV_SYS_ADMIN` in place of `CAP_SYS_TIME`, `-EPERM`). The monotonic
clock does not move, nor does any deadline armed on it: an absolute
`CLOCK_REALTIME` sleep or timer converted its deadline when armed
(inventory).

### Clock steering

`adjtimex` and `clock_adjtime(CLOCK_REALTIME)` (`lxclock.cee`) carry a
`struct timex` to and from the kernel's steered clock
([timer](../../kernel/timer/design.md#steering-the-wall-clock)), which
follows Linux's loop, so an NTP daemon made for Linux steers this clock as
it would that one. Reading needs nothing; any mode but `ADJ_OFFSET_SS_READ`
needs `PRIV_SYS_ADMIN` (`-EPERM`), checked before the values are, as Linux
does. The answer is `TIME_OK`, or `TIME_ERROR` while the clock is not
synchronized. Another clock is `-EOPNOTSUPP`, and an id that is none
`-EINVAL`. The fields of a pulse-per-second source and `tai` read 0, and
`STA_INS` and `STA_DEL` are kept but no leap second follows.

### POSIX timers

`timer_create` and its family (`lxptimer.cee`) decode the `sigevent` and the
times for the kernel's timers
([process](../../kernel/process/design.md#posix-timers)): `SIGEV_SIGNAL`,
`SIGEV_NONE`, `SIGEV_THREAD_ID`, and `SIGEV_THREAD`, which is the C
library's business and a signal here, as on Linux. The clocks are
`CLOCK_REALTIME`, `MONOTONIC`, `BOOTTIME`, `TAI` and the CPU-time clocks;
the coarse, raw and alarm clocks are `-EOPNOTSUPP`. An absolute time of day
is turned into a time from now when it is set, as a timerfd's is: a clock
set later does not move it. The signal's `si_code` is `SI_TIMER`, with the
timer's id, its overruns and its value, in a handler's `siginfo`, from
`rt_sigtimedwait` and in a signalfd's record.

The CPU-time clocks can be named by an id as well, as
`pthread_getcpuclockid` and `clock_getcpuclockid` make them:
`clock_gettime`, `clock_getres` and `timer_create` take a thread's of the
calling process, and `clock_gettime` any process's.

### Watching files

`inotify_init1`, `inotify_add_watch` and `inotify_rm_watch`
(`lxinotify.cee`), and x86-64's `inotify_init`, over the VFS's watchers
([vfs](../../kernel-services/vfs/design.md#watching-files)): Linux's events,
in Linux's order, and its flags (`IN_ONLYDIR`, `IN_DONT_FOLLOW`,
`IN_EXCL_UNLINK`, `IN_MASK_ADD`, `IN_MASK_CREATE`, `IN_ONESHOT`). The
caller must be allowed to read the file. A watcher holds 65,536 watches at
most (`-ENOSPC`). `FIONREAD` gives the bytes a read would.

`/dev/rtc0`, where boot found an RTC (QEMU's CMOS and PL031), answers
two of Linux's requests through the character device's `ioctl` hook,
which `ioctl` calls for a ramfs character node: `RTC_RD_TIME` and
`RTC_SET_TIME` (`PRIV_SYS_ADMIN`, else `-EACCES` as Linux's), a `struct
rtc_time` in UTC; anything else is `-ENOTTY`, and a read or write
`-EINVAL` (there are no update interrupts). BusyBox's `hwclock` needs no
more.

`reboot(magic1, magic2, cmd, arg)` checks, as Linux does, the privilege
(`PRIV_SYS_ADMIN` in place of `CAP_SYS_BOOT`, `-EPERM`), the two magic
numbers (`-EINVAL`) and the command: `RESTART` and `RESTART2` (its
string unread) restart the machine, `HALT` halts it, `POWER_OFF` is
init's exit's power-off (`kernel_reboot`), `CAD_ON` and `CAD_OFF`
succeed and change nothing (no device here reports Ctrl-Alt-Del;
inventory), and kexec, suspend and any other command are `-EINVAL`.
Nothing is synced, as on Linux: BusyBox's `reboot -f` syncs first.

### Filters a program puts on itself

`seccomp(2)`, and `prctl`'s `PR_SET_SECCOMP` and `PR_GET_SECCOMP`
(`kernel/syscall/seccomp.cee`): a classic BPF program over a call's number,
processor, address and six arguments says what becomes of the call. It is
what a browser's, a service manager's and a container runtime's sandboxes
are made of.

- **A program is checked when it is given**, by Linux's rules: only the
  operations Linux takes there, loads of whole words inside the 64 bytes,
  jumps forward and inside, no constant divisor of zero, no shift past 31,
  no scratch word read before every way to it has written it, a return at
  the end; 4,096 instructions at most, 32,768 for all a thread has. So it
  always ends, and running it needs no checks but a divisor in X.
- **The dispatcher asks before anything else about a call**, a number that
  nothing implements among them (Linux's order; the kernel's own filter by
  number is asked after, and only of calls that exist). All of a thread's
  filters are asked, and the strictest answer counts: end the process, end
  the thread, `SIGSYS`, an error number, a tracer's (`-ENOSYS` without one), say it in the log, go ahead. An answer Linux does not know
  ends the process.
- **`SIGSYS`** (`SECCOMP_RET_TRAP`) carries the call's address and number,
  the processor and the filter's 16 bits. The registers are those of the
  call, its number where the result would be, so that a handler can make
  the call in its own way and write the result. Blocked or without a
  handler, it ends the process.
- **Filters are a thread's.** A new thread or process has its maker's, exec
  keeps them, and nothing takes one away. `SECCOMP_FILTER_FLAG_TSYNC` gives
  the caller's to every thread of its process, or to none and answers with
  the id of one that has filters of its own
  (`SECCOMP_FILTER_FLAG_TSYNC_ESRCH`: `-ESRCH`).
- **Strict mode** allows `read`, `write`, `exit` and `rt_sigreturn`, and
  ends the thread with `SIGKILL` for any other.
- A filter's lines in the kernel's log (`SECCOMP_RET_LOG`,
  `SECCOMP_FILTER_FLAG_LOG`) stop after 32, so that no program can fill it.
- A thread with a filter cannot run a native program, whose numbers mean
  something else (`process_filter_blocks_personality`): `-EPERM`.

Linux asks for `PR_SET_NO_NEW_PRIVS` or a privilege first. Here no exec
gains privileges (`PR_GET_NO_NEW_PRIVS` is always 1), so nothing is asked.
Not there: a supervisor that answers for the program
(`SECCOMP_RET_USER_NOTIF`, `SECCOMP_FILTER_FLAG_NEW_LISTENER`; backlog
LX-39), and `PTRACE_O_SUSPEND_SECCOMP`. A native program confines itself by
number ([security](../../kernel/security/design.md) §1f).

**Ownership.** A filter never changes once a thread has it, but for its
count, and it holds the one before it. A thread reads its own chain with no
lock; `process.lock` keeps two writers, a TSYNC and a new thread
apart. A chain put in another thread's place always has that thread's old
one behind it, so a thread caught in the middle of reading is safe.

### Tracing another program

`ptrace` (`lxptrace.cee`, over
[the process layer's tracing](../../kernel/process/design.md#tracing)):
`TRACEME`, `ATTACH`, `SEIZE`, `DETACH`, `INTERRUPT`, `LISTEN`, `CONT`,
`SYSCALL`, `SINGLESTEP` and `KILL`; memory by `PEEK` and `POKE`; registers
by `GETREGS`, `GETFPREGS` and the user area (x86-64) and by
`GETREGSET` (general, floating point; AArch64's thread pointer and call
number; an FS base outside the program's addresses is `-EIO`, and so is
one in the first 64 KiB, which Linux takes);
`GETSIGINFO`, `SETSIGINFO`, `GETEVENTMSG`, `GET_SYSCALL_INFO`; and
the options `TRACESYSGOOD`, `TRACEFORK`, `TRACEVFORK`, `TRACECLONE`,
`TRACEEXEC`, `TRACEEXIT`, `TRACESECCOMP` and `EXITKILL`. The stops, their
order and their status words are Linux's; `wait4` and `waitid` tell of them
whether or not stops were asked for, and `lxtrace` holds them to it.

A call number a tracer changes is the call that is made, its filters
([above](#filters-a-program-puts-on-itself)) asked about the new one; -1 makes
none, and the program gets the result register the tracer left.

`process_vm_readv` and `process_vm_writev` copy between the caller and a
thread it traces that is stopped, or itself.

Where it differs:

- Any thread of the tracer may ask, not only the one that attached.
- `process_vm_readv` of a process the caller does not trace is `-EPERM`,
  and a read of its `/proc/<pid>/mem` `-EIO`, even where Linux would allow it:
  nobody but the process itself reads its memory here.
- A cut-short call shows as `-EINTR` in the registers, not as Linux's
  internal numbers (512 and up), and begins again unless the tracer
  changes that or the call number.
- No hardware breakpoints or watchpoints: x86-64's debug registers read as 0
  and take only that, so a debugger steps instead (backlog LX-40).
- No `PTRACE_O_TRACEVFORKDONE` stop, `PEEKSIGINFO`, `GETSIGMASK`,
  `SECCOMP_GET_FILTER`, x86-64's `NT_X86_XSTATE`, nor 32-bit programs.

### Mounting

`mount(2)` and `umount2(2)` (shell completeness S6; x86-64 165 and 166,
AArch64 40 and 39) are the native `SYS_mount` and `SYS_umount`'s
operation through one shared body, `syscall_mount` and `syscall_umount`
in `kernel/syscall/native.c`: `PRIV_MOUNT` first, then the target
resolved from the caller's directory (P27) and named as the walk reached
it (P32). Neither door can mount what the other cannot.

The translation is the door's (`lxmount.cee`), and which of `mount`'s
calls it is goes by the flags, in Linux's order:

- **`MS_REMOUNT`**: what is refused through the mount at the target, in
  the caller's namespace alone: `MS_RDONLY`, `MS_NOEXEC`, `MS_NOSUID`,
  `MS_NODEV`. (No program here gains anything by its set-uid bit, and no
  filesystem holds device nodes but `/dev`; the last two are kept because
  programs read them back.)
- **`MS_BIND`**, with `MS_REC` or without: a directory or file mounted
  again (`docs/kernel-services/vfs/design.md`, "Binds"). Other flags
  beside it are ignored, as on Linux; a `MS_REMOUNT|MS_BIND` gives them.
- **`MS_PRIVATE`, `MS_SLAVE`, `MS_UNBINDABLE`**: 0 at a mount's root, and
  nothing changes, since no mount here appears in another namespace.
  `MS_SHARED` asks that the namespaces copied from this one later see each
  other's mounts. That is not done (backlog LX-45), and the call is 0 all
  the same, with a line in the log the first time: container tools ask it
  of a folder of their own namespace, and no copy is to see it.
- **`MS_MOVE`**: the mount at the source goes to the target.
- Otherwise something new. The source is a path on Linux; here
  `/dev/NAME` names the block device `NAME`, and one with no such device
  is `-ENOENT`. A source without a slash is the label a filesystem with
  no device ignores; any other path is `-ENOENT`. The type `proc` is
  procfs and `tmpfs` is ramfs. `overlay` shows the directories of its
  options as one (`docs/kernel-services/vfs/design.md`, "Overlays"):
  `lowerdir=`, `upperdir=` and `workdir=`, with a backslash before a comma
  or a colon in a name; its other options say how Linux is to keep its
  marks, and are ignored. A tmpfs takes the options `mode`,
  `uid`, `gid` and `size` (a limit on its file pages), given to the new
  mount's own root whatever the target was called, and those that
  only say how Linux is to do it change nothing; no other filesystem here
  takes options, so a non-empty string is `-EINVAL`.

`MS_SILENT`, the old `MS_MGC_VAL` marker and the flags about access
times change nothing, and an unknown bit is `-EINVAL`. `umount2` takes
`MNT_FORCE`, `MNT_DETACH` and `UMOUNT_NOFOLLOW`; `MNT_EXPIRE` is
`-EINVAL`. `pivot_root` is Linux's, for a mount namespace other than the
machine's; a working directory stays the directory it is, but for the old
root itself, which becomes the new one (every process of the namespace's).

What may not be run through a mount (`MS_NOEXEC`) may not be mapped to run
either: `mmap` with `PROT_EXEC` is `-EPERM` for a file opened through it, and
a later `mprotect` is `-EACCES`.

### Namespaces

`unshare`, `setns` and `clone`'s `CLONE_NEWNS`, `CLONE_NEWUTS`,
`CLONE_NEWIPC` and `CLONE_NEWPID` (`lxns.cee`) make and enter what
`docs/kernel/security/design.md` describes (§1c to §1e and §1h); each
kind lives with what it divides. They are what a container is started
with.

- **A mount namespace and a network are a thread's**, as on Linux: one
  thread of many can `unshare(CLONE_NEWNS)` and has mounts, a root and a
  directory of its own from then on, and so do the threads that it starts
  (`docs/kernel/process/design.md`, "A thread's own view").
  `unshare(CLONE_FS)` gives the last two alone.
- **The other kinds belong to a process here**, and on Linux to a thread:
  a process with more than one thread is `-EINVAL` to `unshare` and
  `setns` for them. A container program with threads of its own uses
  `clone` for these, or a helper with one thread.
- **`CLONE_NEWNET`** gives a network with a `lo` that is down
  (`docs/kernel-services/network/netns.md`). Netlink makes the pairs and
  bridges that join one to the machine's, and moves interfaces; what a
  program sees in `/proc/net` and `/sys/class/net` is its thread's
  network.
- **`CLONE_NEWPID`** gives the child number 1 in the new namespace and the
  parent its number out here. `unshare` and `setns` change only where the
  caller's children start (`/proc/self/ns/pid_for_children`).
- **`setns` into a mount namespace** makes its root the caller's root and
  directory. It takes any fd of `/proc/PID/ns` or of a mounted one, and
  a second argument that is 0 or the kind.
- **`CLONE_NEWCGROUP`** makes the caller's control group the top of the
  tree it sees (`docs/kernel/process/cgroups.md`).
- **`CLONE_NEWUSER`** is `-EINVAL`: not there yet, which is what Linux
  answers when it is built without it.
- All of it takes `CAP_SYS_ADMIN`, and `setns` into a mount namespace
  `CAP_SYS_CHROOT` too, as on Linux (`PRIV_MOUNT` here).

### The AArch64 table

The system-call numbers move out of `linux_abi.h` into
`nr_x86_64.h` and `nr_aarch64.h` (the generic table: `openat` 56,
`read` 63, `write` 64, `exit` 93, `exit_group` 94, `futex` 98, `clone`
220, ...), selected by the architecture; calls that exist only on x86-64
(`open`, `stat`, `pipe`, `dup2`, `fork`, `poll`, `select`, `time`,
`access`, `readlink`, `rename`, `mkdir`, `rmdir`, `unlink`, `creat`,
`getpgrp`, `arch_prctl`) are defined only there and their table entries
are guarded. `struct lx_stat` has the AArch64 layout (128 bytes) under
that architecture, `uname` reports `aarch64`, the thread pointer is
`tpidr_el0` which user code sets itself, `clone` takes `tls` before
`ctid`, and signal frames follow the arm64 layout above. The one
personality source compiles for both; the empty table is gone.
`tests/linux` builds for AArch64 as well (`lxabi.h` carries an `svc`
wrapper and an arm64 `_start`), and the boot test requires `LINUXTEST:
PASS` on both machines.

## Errors

Linux and native errno numbers coincide for every value the kernel
produces (the native table was laid out on the Linux numbers; this
phase added `ENOPROTOOPT` 92), so results pass through unchanged.
`personality_linux.count` is `LX_NR_MAX` (512) and every slot without an
implementation holds `lx_unknown` (filled in once, from
`linux_process_init`, before the first Linux process can make a call):
`-ENOSYS`, `unknown_syscalls++`, the first eight per process logged at
DEBUG (`linux: pid N (NAME): unimplemented system call NR`, NAME the
process's, since roadmap 1.3 R3), so porting work
sees what a program wanted. A number at or above 512 never reaches the
table: the dispatcher's bounds check returns `-ENOSYS` and logs
`syscall: pid N unknown number NR (linux)`. The numbers the personality
knows but refuses -- `rseq`, `clone3` -- are
`lx_nosys`: `-ENOSYS` without the count.

## Ownership, concurrency, memory

`struct linux_state` is allocated by `linux_process_init` after the
image is loaded and freed by `linux_process_release` from
`process_release` and from the creation fail path. Futex waiters live on
the waiting thread's stack. The personality holds no locks of its own
beyond the futex bucket locks; every translated call takes the native
subsystem's locks through the native API. Kernel buffers for structure
translation are on the stack (`struct stat` 144 bytes, `utsname` 390,
`iovec` arrays walked one entry at a time, sockaddr 28) or bounded heap
buffers (`pread64`/`pwrite64`/stream `sendto` 4 KiB chunks;
`getdents64` two buffers of the caller's length, at most 64 KiB;
`recvfrom` at most 64 KiB).

## Security

A Linux process is as untrusted as a native one and goes through the
same validation: every user pointer through `uaccess`, every path
through the VFS, every handle through the table with rights. Nothing in
the personality grants what the native ABI would refuse (invariant 7
read the other way). `uname` lying about the kernel is a presentation
choice, not a privilege.

## Testing strategy

`tests/linux/lxtest.c`: a freestanding x86-64 program with its own
`_start`, raw `syscall` wrappers with Linux numbers, and the Linux
structure layouts written out by hand; it checks every area above and
prints `LINUXTEST: PASS` or `LINUXTEST: FAIL <what>`. `lxhello` prints
one line. Both are built by `tests/linux/linux.mk` with the user flags
and `user.ld` (no crt0, no libc, therefore no CosmoOS note) and carried
in the boot archive under `tests/linux/` (mode 0755 for `tests/`
entries). `/etc/rc.test` runs them; the harness requires their markers
in self-test builds. When `musl-gcc` exists on the build host,
`hello_musl.c` is compiled `-static` with it and run too (`hello from
musl`), and the harness requires that line when the build reported musl
(`HAVE_MUSL=1`); without `musl-gcc`, `MUSL_GCC=` may name any command
with the same interface, such as a wrapper compiling in an Alpine
container. Host tests: `test_linux` compiles the pure conversion
helpers (`compat/linux/lxconv.cee`: flags, stat,
dirent, wait status, sockaddr) under ASan/UBSan, with a recorded digest
over 100,000 inputs. Kernel self-test `linux-elf`: the loader
sees the note in `init` (and a program header address), and its absence
in `lxhello` (whose table is at `0x400040`). Details in `testing.md`.

## Future extensibility

- Stage 2: `PT_INTERP` and file-backed `mmap` for the dynamic linker;
  `clone` with `CLONE_THREAD` once the kernel has user threads; signal
  frames and `rt_sigreturn`; `execve` once the native side has it.
- Stage 3: `epoll`/`poll` (over the object readiness operation that
  milestone 8 added), ~~`sendmsg`~~ (built, the unix-sockets unit), `/proc`.
- Another architecture's Linux ABI (AArch64) reuses everything but the
  numbers table and `arch_prctl`. Phase 13 put the x86-64 table under
  `#if defined(ARCH_X86_64)` and left an empty table elsewhere;
  `linux_process_init/release/auxv` and the conversions are already
  generic, and the AArch64 test programs (`tests/linux`) are excluded
  from that build until the table exists.
