# procfs: API

Mounted at `/proc` during boot (`kernel/core/main.c`, after the boot
archive is unpacked). `mount("none", "/proc", "procfs", 0)` mounts
another instance; a block device is `EINVAL`, since nothing here comes
off one.

## Paths

| Path | Type | Contents |
| --- | --- | --- |
| `/proc` | dir | `.`, `..`, `self`, `net`, `sys`, `thread-self`, the system files, and one directory per visible pid, by number |
| `/proc/self` | symbolic link | to the reading process's directory: `readlink` answers its pid, relative |
| `/proc/thread-self` | symbolic link | to the reading thread's directory, `<pid>/task/<tid>` |
| `/proc/<pid>` | dir, owned by the process's effective user and group | `.`, `..` (which a walk can take: `/proc`), `status`, `limits`, `fd`, `stat`, `cmdline`, `environ`, `cwd`, `exe`, `root`, `maps`, `statm`, `comm`, `mounts`, `auxv`, `mem`, `task` |
| `/proc/<pid>/fd` | dir, 0500 | one symbolic link per open handle, named by its number (roadmap M4) |
| `/proc/<pid>/fd/<n>` | symbolic link | what the handle is: a terminal by its path (`/dev/console`, `/dev/tty`, `/dev/ptmx`, `/dev/pts/N`), a directory by the path it was opened by, else `file:[ino]` or `<kind>:[address]` |
| `/proc/<pid>/status` | file, 0444 | Linux's `Key:\tvalue` lines, then this kernel's own, below |
| `/proc/<pid>/limits` | file, 0444 | one `name: value` line per `COSMO_RLIMIT_*` |
| `/proc/<pid>/stat` | file, 0444 | Linux's record (proc(5)) through field 44: pid, `(name)`, state `R`, `S`, `T` or `Z`, ppid, pgid, sid, tty_nr (Linux's number for the session's controlling terminal: the console 5,1, `/dev/pts/N` 136,N; 0 for none), tpgid (its foreground group, -1 for none), utime, stime, cutime and cstime (the CPU time's user/system split, the process's and its waited-for children's), priority (20 + nice) and nice, num_threads, starttime, vsize (bytes) and rss (pages) of the process's space (0 once it is gone), processor; times in 1/100 s; page faults 0 |
| `/proc/<pid>/cmdline` | file, 0444 | argv, each string NUL-terminated, the first 256 bytes |
| `/proc/<pid>/environ` | file, 0444, the process's own (P5 at the open is the rule) | envp as exec gave it, each string NUL-terminated, the first 4095 bytes; opened only under P5 (`EACCES` otherwise); its size is 0 until opened |
| `/proc/<pid>/auxv` | file, 0444, opened only under P5 | the auxiliary vector the program was started with, as the words on its stack, the `AT_NULL` pair last |
| `/proc/<pid>/cwd` | symbolic link | the working directory's path; under P5 (`EACCES`); `ENOENT` for an exited process or one whose root or mounts are not the reader's |
| `/proc/<pid>/root` | symbolic link | `/`; the same rules |
| `/proc/<pid>/exe` | symbolic link | the executable's traversed name from its exec (`/bin/sh` is `/bin/busybox`); the same rules, and `ENOENT` for an image from the boot archive |
| `/proc/<pid>/maps` | file, 0444, opened only under P5 | Linux's line per region, by address: range, `rwx` and `p` or `s`, offset, device, inode, and `[stack]`, `[heap]` or `[sigpage]`; no file's path |
| `/proc/<pid>/smaps` | file, 0444, opened only under P5 | each line of `maps`, with what of the region is in memory under it: `Size`, `Rss`, `Pss`, `Shared_Clean`, `Shared_Dirty`, `Private_Clean`, `Private_Dirty`, `Referenced`, `Anonymous` in kB, and `VmFlags` |
| `/proc/<pid>/statm` | file, 0444 | the pages mapped and resident, then five zeros |
| `/proc/<pid>/cgroup` | file, 0444 | `0::` and the path of its control group, from where the reader's cgroup namespace starts (`docs/kernel/process/cgroups.md`) |
| `/proc/<pid>/comm` | file, 0644, the process's own | the process's name, which is its first thread's; a thread of the process writes a new one, cut at 15 bytes, and anyone else's write is `EINVAL` |
| `/proc/<pid>/mem` | file, 0666, opened only under P5 | the first thread's memory by address, read and written: for the process itself, and for a tracer while the thread is stopped (`EIO` for anyone else, and where nothing is mapped) |
| `/proc/<pid>/task` | dir, the process's own | a directory for each of its threads, by the number `gettid` gives |
| `/proc/<pid>/task/<tid>` | dir, the process's own | what `/proc/<pid>` has but `task`; `stat`, `status` and `comm` are the thread's (its number as the pid, its name, state, processor and CPU time, `-1` where `stat` has the signal of a process's end), and `mem` asks whether that thread is stopped |
| `/proc/<pid>/mounts` | file, 0444 | as `/proc/mounts`, for the reader |
| `/proc/<pid>/mountinfo` | file, 0444 | Linux's `mountinfo` of the mounts the reader's namespace sees: the mount's number and that of the one it is on, `0:N`, what of its filesystem it shows (`/`, but for a bind), its path, what is refused through it, `-`, type, source, `rw` or `ro` |
| `/proc/<pid>/ns` | dir, the process's own | a link for each of its namespaces, `cgroup`, `ipc`, `mnt`, `net`, `pid`, `pid_for_children`, `user` and `uts`: it reads `uts:[NUMBER]` and leads to a file that holds the namespace. A thread's directory has one too, since a thread can be in a network of its own |
| `/proc/meminfo` | file, 0444 | `MemTotal`, `MemFree`, `MemAvailable` (= MemFree), `Buffers` (0), `Cached` (the page cache), `SwapTotal` and `SwapFree` (the disks swapped to, [memory](../../../kernel/memory/design.md), section 10), `SReclaimable` (0), in kB |
| `/proc/partitions` | file, 0444 | Linux's header, then a line per disk and partition: 259, the minor number its file in `/dev` has, its size in KiB, its name |
| `/proc/swaps` | file, 0444 | Linux's header, then a line per disk or partition swapped to: its `/dev` name, `partition`, its size and what is used of it in kB, and the priority Linux gives by the order they were named (-2, -3), which is only the order here |
| `/proc/stat` | file, 0444 | `cpu` and `cpuN` lines (user = busy, idle; the other columns 0) in 1/100 s, `ctxt`, `btime`, `processes` (the last pid), `procs_running`, `procs_blocked` (0) |
| `/proc/loadavg` | file, 0444 | the 1, 5 and 15 minute averages, `running/threads`, the last pid |
| `/proc/uptime` | file, 0444 | seconds since boot and the CPUs' idle seconds summed, to 1/100 s |
| `/proc/version` | file, 0444 | `Linux version`, uname's release (`6.0.0-cosmo`), the compiler in parentheses, then uname's version (`CosmoOS`, its version, the build) (shell completeness S3) |
| `/proc/cpuinfo` | file, 0444, beyond a page on a machine of more than a few dozen CPUs | a block per online CPU: `processor\t: N`, then the boot CPU's identification in Linux's names -- x86-64 `vendor_id`, `cpu family`, `model`, `model name`, `stepping`; AArch64 `CPU implementer`, `CPU architecture`, `CPU variant`, `CPU part`, `CPU revision` -- and a blank line |
| `/proc/filesystems` | file, 0444 | the types `mount` takes, one a line, `nodev` before those that take no device |
| `/proc/mounts` | file, 0444 | one line per mount the reader's namespace sees, root first: source (`/dev/<disk>` or the filesystem's name), path (space, tab, newline and backslash as `\ooo`), type, `rw` or `ro`, `0 0` |
| `/proc/sys` | dir, 0555 | `kernel` (`ostype`, `osrelease`, `version`, `hostname`, `pid_max`, `ngroups_max`, `cap_last_cap`, `random/boot_id`, `random/uuid`, `random/entropy_avail`, `random/poolsize`), `vm` (`overcommit_memory`, `max_map_count`), `fs` (`file-max`, `nr_open`), `net` (`core/somaxconn`, `ipv4/ip_forward` (0644: `1` has the machine forward for its bridges, [networks of their own](../../network/netns.md); needs the `net` privilege), `ipv4/ping_group_range` and `ipv4/conf/INTERFACE/` with `rp_filter`, `arp_notify`, `forwarding` and `route_localnet` (0644, the same privilege; [settings of one interface](../../network/netns.md)), `ipv4/ip_local_port_range`, `ipv4/tcp_syncookies`): directories, and files of one line, 0444 |
| `/proc/net` | dir, 0555 | `.`, `..` (`/proc`), and the files below (shell completeness S1) |
| `/proc/net/dev` | file, 0444 | Linux's two header lines, then one line per interface: received bytes, packets, errors, drops, then 0 for fifo, frame, compressed and multicast; the same for transmit (colls, carrier, compressed 0) |
| `/proc/net/route` | file, 0444 | Linux's header and a line per IPv4 route (the default first), each padded to 127 characters: interface, destination, gateway and mask as native-endian hex, flags (`0001` up, `0003` up through a gateway), the rest 0 |
| `/proc/net/arp` | file, 0444 | `IP address`, `HW type` (`0x1`), `Flags` (`0x2` complete, `0x0` resolving), `HW address`, `Mask` (`*`), `Device` |
| `/proc/net/tcp`, `tcp6` | file, 0444 | Linux's header and a line per pcb of that family, padded to 149: slot, local and remote address:port in hex, Linux's state number, the send and receive queues (a listener's backlog and queued children), uid 0, inode 0 |
| `/proc/net/udp`, `udp6` | file, 0444 | the same for each bound UDP pcb, padded to 127: state `01` connected, else `07`; the receive queue in datagrams; drops last |
| `/proc/net/if_inet6` | file, 0444 | one line per IPv6 address (`lo`'s `::1`, scope `10`; a link-local one, `20`; any other, `00`, or `40` in `fec0::/10`): the address as 32 hex digits, ifindex, prefix length, scope and flags (`80` lasting, `40` being asked about, `20` deprecated, `08` a duplicate) in hex, the name |
| `/proc/net/ipv6_route` | file, 0444 | one line per IPv6 route: network and prefix length, `0`/`00`, the next hop, metric, `0`, `0`, Linux's `RTF_*` flags, the interface; the link-local network last |

`status` holds, in Linux's format, `Name`, `Umask` (octal), `State` (the
letter of `stat` and its word: `R (running)`, `S (sleeping)`, `T
(stopped)`, `Z (zombie)`), `Tgid`, `Pid`, `PPid`, `Uid` and `Gid` (real,
effective, saved, filesystem: the effective again), `VmSize` and `VmRSS`
in kB (absent once the space is gone), `Threads`, and `CapInh`, `CapPrm`,
`CapEff`, `CapBnd` and `CapAmb` in 16 hexadecimal digits (the first and
the last are 0), `NoNewPrivs` (1: no program here gains anything by being
executed) and `Seccomp` (2 when the first thread has a filter, else 0),
which a container tool reads to know whether there are filters; then this
kernel's own:
`Privs` (roadmap M5: the privileges by name, `mount sys_admin net proc
cred device` or a subset, `none` when there are none), `Domain`,
`Syscalls`, `Cpu_ns`. Until shell completeness S3 the lines were
lower-case `key: value` (`name`, `pid`, `state: running` ...); `priv`
reads `Privs:`. No file renders a
kernel address (an open handle that is not a file or a terminal is named
by its kind alone).
`uid_map` and `gid_map` say that every id is itself, and `setgroups`
`allow`: there is one user namespace.
`limits` names `as`, `mem`, `nofile`, `nproc`, `vmem` and `nice`, with
`unlimited` for `COSMO_RLIM_INFINITY`.

`fd` and its links answer only the process's own user and the
privileged (`ENOENT` to anyone else, as for a pid the caller may not
see): which files a process holds is its own business. musl's `ttyname`
reads them, so `tty` names a pty slave.

A pid the caller may not see does not exist: `lookup` and `readdir` both
apply `process_visible_to_current`, the same rule `procinfo` uses, and a
pid that fails it is `ENOENT` rather than `EACCES`.

## Errors

| Error | When |
| --- | --- |
| `ENOENT` | a name not in the table above; a pid that does not exist or that the caller may not see |
| `ESRCH` | opening a file of a process that has already exited |
| `EACCES` | opening `environ`, `auxv`, `maps` or `mem`, or reading the `cwd`, `root` or `exe` link, of a visible process the reader may not look inside (P5) |
| `EINVAL` | mounting with a block device; writing the `comm` of another process |
| `EIO` | `mem`: an address with nothing at it, or a reader that is neither the process nor the tracer of a stopped thread |
| `ENOMEM` | no memory for a vnode or a listing |

Only `comm` and `mem` are writable: the other files are `0444` and the
directories have no `create`, `mkdir`, `unlink` or `rename`, so a write is
`ENOTSUP` from the VFS.

## What is deliberately absent

Anything system-wide not on P4's list: those are `sysctl` names, which
is a curated list, and a second spelling of a fact is how a namespace
rots (invariant P2); `/proc/sys` has the few Linux programs read. `/sys` is a
file system of its own (`../sysfs/`).
