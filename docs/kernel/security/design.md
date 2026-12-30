# Security: design (access control and resource limits)

Audit milestone 6 (`docs/audit/2026-09-post-roadmap-audit.md` §19;
findings #6, #24 and the `klog`/`procinfo` part of #31). The Prompt #3
fix pass gave the kernel POSIX-shaped credentials (`kernel/cred.h`),
one privilege predicate, discretionary file permissions, creator
ownership of new files, `setres*` and privilege gates on `mount`,
`umount`, `klog`, `kill` and reserved ports (`docs/kernel/process/design.md`
"Credentials", `docs/kernel-services/vfs/design.md` "Permissions").
This milestone records the decision the audit asked for, adds the
missing primitive, and bounds what an unprivileged process can consume.

## 1. The privilege model: operation-specific privileges

**Decision (roadmap M5, replacing the interim `cred_privileged` rule).**
A process holds a subset of a small fixed set of privileges, a bitmask in
`struct credentials` (`privs`; `PRIV_*` in `kernel/cred.h`, `COSMO_PRIV_*`
in the ABI; at most 16 in 1.0):

| Privilege | What it allows |
|---|---|
| `PRIV_MOUNT` | `mount`, `umount` (both doors: the Linux personality's `mount(2)` and `umount2(2)` share the native calls' body, `syscall_mount` and `syscall_umount`, shell completeness S6), `switch_root`; a new mount namespace and a child's root (`COSMO_SPAWN_NEWMOUNTNS`, `SETROOT`); `chroot` (shell completeness S4) |
| `PRIV_SYS_ADMIN` | sysctl writes (`SYS_sysctl_set`, `sethostname`), `/dev/blkctl`, `/dev/fsctl`, `klog`, an unthrottled `log`, a new domain or uts namespace, overriding file permissions, ownership and the sticky bit (and so giving a file a new owner: `chown`, shell completeness S4), and a SysV shared memory segment's permissions and removal (`kernel/ipc/shm.cee`, whose C tested `euid == 0` directly); module load and unload would be here, but there is no door for them (modules load from the boot archive only); rebooting, halting and powering off (`reboot(2)`, `SYS_reboot`) and any signal to init but the probe (which is how BusyBox's `reboot`, `halt` and `poweroff` ask init), setting the wall clock (`settimeofday`, `clock_settime`) and the RTC (`/dev/rtc0`'s `RTC_SET_TIME`): shell completeness S5, in place of Linux's `CAP_SYS_BOOT` and `CAP_SYS_TIME` |
| `PRIV_NET` | `/dev/net/tapctl` (netctl configuration), binding a port below 1024 |
| `PRIV_PROC` | signalling any process (init also needs `PRIV_SYS_ADMIN`, security S20), seeing and inspecting any process (`procinfo`, `/proc`), raising a resource limit |
| `PRIV_CRED` | spawning with other ids (`SETCRED`), changing uid, gid and groups beyond the POSIX unprivileged rule |
| `PRIV_DEVICE` | opening raw device nodes: `/dev/net/tap`, `/dev/vmm` (what `vmctl` needs) |

Rules the code enforces:

- **Every privileged operation names one privilege** and asks
  `cred_has(c, PRIV_X)`, which is true when the process holds the bit
  **and** its effective uid is 0: a process that moves only its
  effective uid away (`seteuid` to act as a user) acts as that user until
  it moves back, as Linux's effective capability set works. Effective uid
  0 by itself grants nothing:
  `cred_privileged` is gone. The table of the thirty sites it had, and the
  privilege each now asks for, is in the M5 report
  (`docs/audit/2026-10-12-m5-security-baseline-report.md`).
- **A part of one** is asked for where Linux has a capability of its own
  for the act: `cred_has(c, CRED_CAP(n))`. Each privilege is a set of
  Linux's 41 capabilities (`cred.cee`, "Parts"), and a process that never
  gave up a part holds its privileges with all of them (`caps` is 0). A
  container's root is given eleven: once a process keeps only some
  (`cred_capset`, from the Linux `capset` or at an exec from the bounding
  set), `caps` counts what is left, and decides. A check of a whole
  privilege is then a check of its heart: `SYS_ADMIN` for `PRIV_MOUNT` and
  `PRIV_SYS_ADMIN`, `NET_ADMIN` for `PRIV_NET`, `SYS_PTRACE` for
  `PRIV_PROC`, `SETUID` with `SETGID` for `PRIV_CRED`, `SYS_RAWIO` for
  `PRIV_DEVICE`. So that root may give files away, bind port 80 and end its
  own programs, and may not mount, set the clock, change the network or
  read another program's memory. Asked for as parts are: overriding a
  file's mode, owner and the sticky bit (0 to 3), signalling (5), the ids
  (6, 7), low ports (10), raw sockets (13), locked memory (14), restarting
  (22), limits (24) and the clock (25).
- **Init starts with all of them**: a kernel-created process takes
  `cred_kernel`, whose `privs` is `PRIV_ALL`; kernel threads have the same.
- **Inherited, and only ever dropped.** Fork, spawn and exec copy them.
  `COSMO_SPAWN_DROPPRIV` with `priv_drop` gives a child fewer; nothing
  gives one back -- there is no call that adds a privilege, a child's are
  its parent's less what was dropped, and exec of any file changes
  nothing (there are no setuid or file privileges). The only other change
  is the **id rule**: credentials that had a 0 among their real,
  effective and saved uids and have none after a `setres*uid` or a
  `SETCRED` spawn lose every privilege (`cred_ids_changed`), as Linux
  clears capabilities on setuid -- a server that switches to a user's ids
  leaves that user nothing it held. Changing back to uid 0 adds nothing.
  No new native call was needed: the drop happens at spawn. A Linux program
  has `capset` and `prctl`'s bounding set.
- **Credentials are otherwise the process's own**: uids, gids and groups
  change only through that process's own `setres*`/`setgroups`, under the
  POSIX rule without `PRIV_CRED` and freely with it.
- **Raw devices name their privilege** in `chrdev_ops.open_priv`, checked
  in `ramfs_chr_open` on top of the node's mode, so `chmod` cannot open
  them to everyone; every later use checks again (`blkctl` and `fsctl`
  commands, `tapctl` writes, `/dev/net/tap` reads and writes,
  `SYS_vm_create` on a `/dev/vmm` handle), since a handle can outlive
  the privilege that opened it or be passed to a child that never had it.

The service manager gives each service exactly what its file lists
(`privileges net cred`, `docs/userland/design.md`, "Services"); a file
without the line runs the service with the supervisor's. The ssh server
the installer configures has `net` (port 22) and `cred` (a session's
`setgid`/`initgroups`/`setuid`) and nothing else, so a root login over ssh
can neither mount, administer, signal others' processes nor open raw
devices. **That containment is not durable**: the session is uid 0, uid 0
owns `/etc`, and plain owner permissions let it rewrite a service file or
init's scripts, which run with every privilege at the next boot or
restart. Closing that needs logins that are not root, or system
configuration that writing needs a privilege for -- an inventory line,
not 1.0 work this milestone was given. `/sbin/priv` shows a process's privileges and runs a command
with fewer (`priv -d mount -- cmd`, `priv -k mount -- cmd`).

What remains as before: no setuid executables (`S_ISUID`/`S_ISGID` are
stored and ignored), credentials named at spawn (`COSMO_SPAWN_SETCRED`)
start with no supplementary groups, `procinfo` shows a viewer without
`PRIV_PROC` only processes of its own real uid, `log` is a token bucket of
64 lines refilling at 16 per second for a process without
`PRIV_SYS_ADMIN`.

### Parts of a privilege

A container's root may give files away, bind port 80 and switch to a
user, and may not mount or configure the network: Linux splits root's
power into 41 capabilities and leaves it eleven or so. The six privileges
are not split. Each is said to be made of some of Linux's capabilities
(`capsOf` in `kernel/process/cred.cee`), and while a process has asked
for nothing less, holding a privilege is holding all of its parts.

`capset` and a `prctl` that drops from the bounding set are what asks for
less. From then on `credentials.caps` says which are left, and decides:

- A check of a part, `cred_has(c, CRED_CAP(n))`, asks for that one. These
  are the checks where Linux's own rule is that narrow: changing a file's
  owner, passing over a file's mode, ports below 1024, raw sockets,
  signals to others, uids and gids, `chroot`, the clock, `reboot`, locked
  memory and limits.
- A check of a privilege as a whole asks for its heart: `SYS_ADMIN` for
  `PRIV_MOUNT` and `PRIV_SYS_ADMIN`, `NET_ADMIN` for `PRIV_NET`,
  `SYS_PTRACE` for `PRIV_PROC`, `SETUID` and `SETGID` for `PRIV_CRED`, and
  `SYS_RAWIO` for `PRIV_DEVICE`. So every check that names no part stays
  shut to a container.

A process that never asks has no counted set, and nothing about it
changed. Nothing gives a part back, as nothing gives a privilege back: a
file has no capabilities of its own, and exec adds none. A capability
dropped from the bounding set goes at the next exec, as on Linux.

## 1b. Per-process roots

A process has a root. Every absolute path starts there and `..` stops
there — two of the three ways a path can climb out of a directory, both
closed — so a process given a root below the global one cannot name
anything outside it. The third is a symbolic link whose target is
absolute, and it is closed the same way: the expansion hands the target
to the walk as a path, and a path beginning with `/` starts at the
calling process's root (`docs/kernel-services/vfs/design.md`, "Symbolic
links and the walk"). A child rooted at a jail writing through such a
link lands inside its own root, which the user-mode jail test asserts
from both sides. This is the filesystem half of what a container
needs, and it is a primitive rather than a container: nothing here knows
what a container is.

The root test happens **before** the step that leaves a mount through
its mountpoint, and the order is the whole of it. A process rooted at a
mounted filesystem stands on that filesystem's root vnode; crossing
replaces it with the covered vnode underneath, which is a different
vnode and no longer equal to the root, so a check made afterwards never
matches and the walk climbs out of the very mount it was confined to.

A rooted child also **starts at its root**: it does not inherit the
caller's working directory. Inheriting it would leave the child standing
outside its own root, where every relative path reaches outside and
`..` climbs to the global root instead of stopping — the confinement
bypassed by doing nothing at all. For the same reason a root and an
explicit working directory are not offered together (`-EINVAL`): the cwd
would have to be resolved in the child's namespace to know it lies
inside the root, and `spawn` resolves paths in the caller's.

It is set at `spawn` alone, never on a running process, and the path is
resolved in the caller's namespace. Two consequences that are the whole
security argument:

- **Confinement only tightens.** A confined caller can only name
  directories inside its own root, so a child is confined at least as
  much as its parent, and no operation widens a root.
- **Setting one is privileged**, like setting credentials: a process
  that could root itself anywhere could root itself at a directory whose
  contents it chose. Privilege flows down and never up (§1).

The executable is found in the caller's namespace before the child
exists, so a confined child needs no copy of its own program inside its
root. What it runs *afterwards* it must find in there — a shell in a
jail has its builtins and not `/bin/echo` — which is worth knowing
before it looks like a bug.

A handle cannot be used as a path base — nothing in the system opens
relative to a directory handle — so passing a child a handle to a
directory outside its root gives it no way to name anything through it.
That is a property of the current syscall surface rather than a defence,
and an `openat` would have to be written with this in mind.

Mount namespaces (§1d) and process domains (§1c) are apart from it; a
running process gets a new root by `chroot`, below, or by `pivot_root`,
which changes the root of its whole mount namespace.

**Abstract unix socket names are scoped by the root** (the unix-sockets
unit, `docs/kernel/ipc/design.md`). Linux's abstract namespace is
global; here the registry keys an abstract name by the binding
process's root vnode as well as the bytes, and a lookup uses the
caller's root, so a jailed process sees only the abstract sockets bound
under the same root -- a socket named in the filesystem is already
inside or outside the root by its path. The user-mode jail test
asserts both: a rooted child's connect to the parent's abstract name is
`ECONNREFUSED`, and to the parent's path `ENOENT`, while an unjailed
connect to the same abstract name succeeds.

**`chroot`** (shell completeness S4) gives the calling process a root
after it was made, under `PRIV_MOUNT`, the privilege that gives a child
one. The directory is found in the caller's own root, so a root still
only tightens. The working directory moves to the new root with it, for
the reason a rooted child starts at its root: Linux leaves it where it
was, outside, where every relative path reaches out and `..` never meets
the root -- the classic chroot escape, which here cannot start. The root
changes under the process lock, with the working directory, and is read
only through `vfs_current_root`, which takes its reference under the same
lock (the process layer's P39): a walk on another thread holds the old
root it began with, never a freed one, and uses that one root for the
whole walk; and `chroot` is refused where another thread shares the
caller's view, so none can be resolving a path across the change. A
directory handle opened before the chroot -- or handed to
a process with a narrower root -- is refused as a lookup base (`openat`
relative to it, `fchdir` into it: `-EACCES`), so open handles are not a
way out either; Linux allows both, which is why its chroot is not a
boundary.

## 1c. Process domains

A process belongs to a domain (`kernel/process/domain.cee`). The system
boots in domain 0; a spawn may start a new one, which the child and its
descendants belong to and which nothing leaves. A domain is started
inside its starter's, so they are a tree, at most 32 deep below domain 0. A
process sees in `procinfo` and `/proc`, and may signal, the processes of
its own domain and of those inside it, and no other; so domain 0 sees and
signals all of them.

That asymmetry is the point: a host has to be able to manage what it
started, and what it started must not be able to reach back. It is the
same shape as the root — privilege flows down — and starting a domain is
privileged for the same reason.

Two details that are choices rather than accidents:

- A signal to another domain is `-ESRCH`, not `-EPERM`. Refusing with
  "not permitted" would confirm that the pid exists, which is the one
  thing the domain is meant not to tell. That holds for both ABIs: a
  Linux program's calls find another process by `lx_process_lookup`
  (`compat/linux/sigcalls.cee`), which goes by the domain (SEC-21).
- The process that starts a domain reports **no parent**: its real
  parent is outside, and naming that pid would leak one number out of
  the thing the domain hides. That is also what a process at the top of
  a tree conventionally reports.

Identifiers come from a counter that starts at 1 and never wraps or
repeats: a reused identifier would merge two sets of processes into one
domain, and a wrapped one would eventually be 0, which is the host's.
Exhaustion refuses the spawn. A domain is a record that is counted: its
members hold it, and the domains inside it, a process whose children are
to start in it, and an open file that names it (`/proc/PID/ns/pid`).

**A domain may have numbers of its own**, and is then what Linux calls a
PID namespace. The native spawn's (`COSMO_SPAWN_NEWDOMAIN`, a service's
`domain yes`) has none: its members read the machine's numbers. The
Linux personality's (`CLONE_NEWPID`) has, because the first process of a
container must be 1 to itself: init programs ask.

The machine's numbers are given out in order and never twice, so the
domain's are the same less a constant, what had been given out before
its first process. Nothing is kept for each process, and a number names
one process for the domain's life, as the machine's do. It has a cost
that is accepted: the numbers inside skip whenever something outside
starts, so a container can tell that the machine is busy, and how busy,
though not with what. Linux's are dense. The numbers of threads after a
process's first come from a range of their own, past every pid
(`PROCESS_TID_FIRST`), and are the same for every reader.

Every call that takes a number or gives one translates it, in both ABIs:
`pid_meant` for what the caller names, `pid_shown` for what it is told
(0 for a process outside), `process_number_in` for a process that one of
another domain will read of (a signal's sender, a socket's peer).

- **The first process is the domain's init.** Orphans inside become its
  children. A signal from inside that it has no handler for does nothing,
  SIGKILL and SIGSTOP among them, as Linux has it; from outside they do
  what they always do. One that init blocks waits for it all the same, since
  the init programs of containers take their signals with `sigwait` or a
  signalfd; if init lets it in without a handler, it does nothing then
  (`domain_spares`, asked where a signal is routed and where it is taken).
  A first process that never ran, because there was no memory for its
  thread, was none: the next one is.
- **When init ends, all of the domain ends first.** `domain_end` runs in
  its exit: it closes the domain to new processes under the lock that
  `domain_enter` takes them in under, kills what is there, and waits until
  they are gone. A domain without its first process would hold processes
  that nobody inside can adopt.

Not done here: any accounting per domain.

## 1d. Mount namespaces

A process belongs to a mount namespace: the set of mounts it can see, and
where each is. A spawn may start a new one, which begins as a copy of the
parent's view and diverges from there. A mount made afterwards is visible only in the
namespace that made it, and an unmount only removes it from the
namespace that asked.

This completes the pair the root started. A root says which subtree a
process may name; a namespace says what is attached inside it. Without
the namespace a confined process still shares the mount table with
everything else, so anything it mounts appears system-wide and anything
mounted system-wide appears under its root. Starting one is privileged,
like the root and the domain, and for the same reason: privilege flows
down.

**A namespace copies the view, not the filesystems.** A mount is one
filesystem instance -- a vnode cache, an open transaction, a device --
and duplicating it would give two namespaces two views of one disk with
two sets of dirty state, which is not isolation but corruption. So a
mount carries the set of namespaces that can see it, a new namespace
adds itself to every mount its parent could see, and the filesystem is
mounted exactly once no matter how many namespaces show it.

Three details that are choices rather than accidents:

- **Unlink and rename stay conservative.** A directory that is a
  mountpoint in *any* namespace refuses to be removed or renamed, even
  from a namespace that cannot see that mount. A mount is attached to
  the vnode, not to the path, so a namespace that cannot see it is
  exactly the one with no basis to decide its fate.
- **The last namespace out unmounts.** A mount that no namespace can
  see is unreachable, so a namespace that goes away takes with it every
  mount only it could see -- children before parents, since a nested
  mount holds a vnode of the one below it. This is the same rule as
  everywhere else in this kernel: nothing is released while its fate is
  unknown, and a mount nobody can reach whose data was never committed
  is exactly that. What still uses such a mount keeps it: an open file
  on it, a process's directory in it, another namespace's mount nested
  on one of its directories. It waits, whole and reachable by no path,
  on the orphans' list, and the orphan reaper (a kernel thread, started
  at the first orphan that has to wait, nudged by every vnode put while
  one does) tears it down when its last such reference goes, as Linux's
  lazy unmount does. A namespace's last holder cannot be refused, so the
  answer is to wait, not `-EBUSY`. Before 2026-11-08 the mount was torn
  down at once, and whatever still used it then used freed memory
  (found by `tests/host/test_vfs.c`).
- **The system's root is every namespace's until it has another.** It
  is not on the visibility machinery: a namespace needs a root, and one
  that has made none of its own (`pivot_root`) has the system's, which
  it cannot unmount. After `pivot_root` the namespace holds the old root
  as an ordinary mount, on the directory it named for it, and may let go
  of it; the processes of other namespaces are not touched
  (`docs/kernel-services/vfs/design.md`, "A namespace's own root").

**Where a mount is belongs to the pair**, not to the mount: each
namespace has its own record of the directory the mount covers there,
its name, and what is refused through it (read-only, no programs run). So
a mount moved, or made read-only, in one namespace is where and what it
was in the others.

A namespace is entered by being spawned into it, by a Linux program's
`unshare` and `clone`, and by `setns` on a file that names it (§1h).

Not done here: mount propagation. A mount made in a namespace appears in
no other, which is what Linux's `MS_PRIVATE` asks for; `MS_SHARED` is
refused rather than accepted and not done.

## 1e. The uts namespace, and a hostname to put in it

The machine had no name. `uname` reported the constant "cosmo" to a
Linux binary and nothing else asked, so the first half of this is
introducing a hostname at all: a name a privileged process sets
(`sethostname`), anyone reads (`gethostname`), `uname` reports and
`sysctl kernel.hostname` shows.

The second half is that a name a contained process reads should be the
name of its container, not of the machine underneath it -- which is the
whole reason the thing exists. So the hostname lives in a **uts
namespace**: a spawn may start a new one holding a copy of the caller's
name, and setting it there changes nothing outside.

It is by far the smallest of these primitives -- one string, no
lifetimes to get right, nothing to unmount -- and it is here because
software asks the machine its name and believes the answer. A contained
process that reports the host's name is telling every log line and every
peer something false about where it is running.

Two details that are choices rather than accidents:

- **The domain name is not namespaced, and is not settable.** `uname`
  reports the constant "(none)". Linux carries `domainname` in this
  namespace for NIS, which nothing here has ever used; a second string
  with a second syscall and no reader would be scaffolding, not a
  feature. The namespace holds what something actually reads.
- **Reading is unprivileged, setting is not.** A name is not a secret
  -- every process that logs anything wants it -- but a process that
  could rename the machine could make another one's logs and its peers'
  records say whatever it liked.

Not done here: any relationship between a hostname and the network
stack, which does not consult one.

## 1f. The syscall filter

A process may narrow the set of system calls it is allowed to make. The
filter is a bitmap indexed by system-call number in the process's own
personality: bit set, the call is allowed; bit clear, the process is
killed. It is installed with `syscall_filter`, inherited by children,
and can only ever be narrowed -- installing intersects with what is
already in force.

**It is the one primitive here that is unprivileged**, and the reason is
the whole shape of it: every other one decides what a subtree of
processes may see or reach, so starting one has to be privileged.
This one only ever takes authority away from the caller and its
children. A process that could not restrict itself would be unable to
do the one safe thing it can do without asking anyone.

Inheritance follows for the same reason confinement does elsewhere: a
child that could shed its parent's filter would make the filter one
spawn away from meaningless.

**A denied call kills the process** (`SIGSYS`, 31, so the exit status is
159 and says which of the ways to die this was). The alternative --
returning `ENOSYS` or `EPERM` -- was considered and rejected: a filter is
a statement about what this program will ever need, so a call outside it
means the program is not doing what it was confined to do. That is
either a bug or an exploit, and both are better stopped than handed an
error code and allowed to continue into a state the author never tested.

**Some calls cannot be denied.** `exit` always works: a process must be
able to stop, and a filter that kills a process for exiting is a filter
that turns every clean shutdown into a signal death. `sigreturn` is
likewise always allowed in the native personality, and `exit_group` and
`rt_sigreturn` in the Linux one -- a signal handler must be able to
return, or the first signal after a filter is installed is fatal for a
reason that has nothing to do with the filter. Two more joined the native
set as the library grew into them: **`thread_exit`** (a thread that cannot
exit cannot be stopped) and **`set_tls`**, because every native program
installs its thread block before `main`, so a filter that omitted it would
kill every child of a filtered process during startup -- a program that
cannot reach its own `main` is not confined, only destroyed. The same start
is why **`mprotect` to `PROT_READ` alone** is in the set: a program that moves
seals what its relocations wrote before `main`, and a call that can only give
writing and running away takes nothing a filter protects. The set is
named by the personality, which owns the numbering.

**The filter reads the number and nothing else.** It does not inspect
arguments (that one `mprotect`'s access, a number in a register that the kernel
has its own copy of, is the exception), and that is a decision rather than a missing feature.
Arguments live in user memory, so a filter that read one would be
checking a value the process can change between the check and the call
-- the classic way argument-inspecting filters are defeated. A system
call's *number* is fixed by the time the kernel has it. A filter that
can only say things that stay true is worth more than one that can say
more.

Bits beyond the mask the caller supplies are treated as **clear**, so a
program built against a smaller system-call count denies the calls it
has never heard of rather than allowing them. Unknown means denied, in
the direction that fails safe.

The filter is asked only of calls that **exist**. A number the kernel
does not implement answers `ENOSYS` whether or not a filter is
installed: a filter takes away authority the process would otherwise
have, and installing nothing must change nothing. Turning a nonexistent
call into a signal death would also make the filter's presence
detectable by a program that never tripped it.

Not done here: any filtering on arguments or on the caller's state, a
way to read the current mask back, and any notification to another
process (seccomp's user notification), which needs a supervisor this
system does not have.

**A Linux program has Linux's filters** (`kernel/syscall/seccomp.cee`;
[Linux personality](../../compat/linux/design.md#filters-a-program-puts-on-itself)),
because its sandbox was written for them. They see a call's arguments, and
the objection above still holds: they see the six registers, which are fixed
by then, and never what a pointer points to, which is why such a sandbox
refuses `openat` whole and has another process open files. They are asked
before this mask, of every number, and neither loosens the other. Whatever is
installed is kept through `fork`, new threads and `exec`, and a filtered
thread cannot run a program of the other personality, whose numbers its
filter was not written for.

## 1g. The audit log

What a privilege was used for, and what was refused, one line of text each
(`kernel/process/audit.cee`, its C interface generated as `audit_types.h`):

    mount[212] uid 0: mount /data
    mount[340] uid 1000: mount: refused
    sshd-session[91] uid 1000: took this uid, was 0

**What is recorded.** An operation that asks for a privilege and changes the
machine calls `cred_use(priv, what, on)` where it called
`cred_has(cred_current(), priv)`: the answer is the same, and the act is on
record, or its refusal. These are mounting and unmounting, `sysctl` writes,
the host name, the system clock and the hardware's, `reboot`, the network's
configuration (`tapctl`, the interface, route and neighbour ioctls), ports
below 1024, opening `/dev/blkctl` and `/dev/fsctl`, and writing or
formatting a disk. Beside them: a process whose real or effective uid
becomes another, a change of uid that is refused, and a signal that is
refused. An entry that refuses before it has read its path records the act
without one.

What decides only what is shown (another user's processes in `/proc`), a
file refused by its mode, and the override of file permissions are not
recorded: there are too many of them, and they would bury the rest. The
kernel's own threads are not either.

**The ring.** The records are 16 KiB in the kernel, apart from its log: that
one is on the console, and any program may write to it. A control character
in a name is written as `?`, so no file or program name can end a record or
begin another. The same act of the same process is told once in ten seconds;
different ones are held to 32 at once and eight a second after that. The next
record says how many were left out before it.

**Reading it.** `/dev/audit` is root's (0400) and takes `PRIV_SYS_ADMIN` to
open. A read gives whole records after those already read, and nothing when
there are none; a reader that falls behind the ring is told how much it
lost. `klogd` keeps them, with the time, in `/var/log/audit`
(docs/userland/design.md, "syslogd").

**What it is not.** Whoever holds `PRIV_SYS_ADMIN` can write the file, and a
process killed with it takes at most two seconds of records along. It says
what was asked, not whether the operation then succeeded.

## 1h. Namespaces for a Linux program

What §1c to §1e divide, Linux's container programs ask for by name:
`clone` and `unshare` with `CLONE_NEWNS`, `CLONE_NEWUTS`,
`CLONE_NEWIPC` and `CLONE_NEWPID`, and `setns` on a file of
`/proc/PID/ns` (`compat/linux/lxns.cee`,
[the Linux personality](../../compat/linux/design.md), "Namespaces").

**System V shared memory** has namespaces for this and for nothing else
(`kernel/ipc/shm.cee`): a key and an identifier name a segment of the
caller's namespace alone, and a namespace's segments go when its last
holder does. Being a number that nothing else had, and counted, is all
that such a namespace is, so it is a record of `domain.cee`'s that no
process is a member of.

**Making or entering one takes `PRIV_SYS_ADMIN`**, whatever the kind.
Entering a mount namespace takes `PRIV_MOUNT` as well, which `chroot` does:
the caller comes out at that namespace's root, whatever root it had. Linux
lets anybody do it inside a user namespace, where root is root of
nothing outside. There is no user namespace here, `CLONE_NEWUSER` is
`-EINVAL`, and a container's root is the machine's uid 0 with whatever
privileges it was left. So what holds a container's root in is its
bounding set, its filter and its namespaces, and not its uid: a container
is to be started without the privileges it has no use for, as container
programs do by default.

**A process enters no domain that is not inside its own**, so `setns`
leads down the tree and never up; and the process that calls `unshare` or
`setns` for a PID namespace stays where it is, with the number it has,
and its children start there. The other kinds have no tree: whoever has
a file of one and the privilege goes in, to the machine's own too. A
container that has neither the privilege nor another's `/proc` has no
such file.

## 2. Resource limits

`struct rlimits` is one 64-bit value per resource, inherited by copy at
spawn (after `SETCRED`, the limits still come from the parent) and owned
by the process like its credentials:

| Resource | Bounds | Enforced where | Default |
|---|---|---|---|
| `COSMO_RLIMIT_AS` | bytes of user address space mapped by regions (segments, stack, `mmap`, `brk`) | `vm_user_map_anon`: `-ENOMEM` | none |
| `COSMO_RLIMIT_MEM` | bytes of anonymous memory populated (resident frames) | demand-zero fault: over the limit is "no memory" (fatal to the process for a user touch, `-EFAULT` inside a copy); populated maps (ELF load): `-ENOMEM` | three quarters of the memory, 128 MiB at least |
| `COSMO_RLIMIT_NOFILE` | open handles | `handle_install`: `-EMFILE` | 1,024, which the process may raise itself to one for every 64 KiB of memory (1,024 at least, `HANDLE_TABLE_MAX`, 65,536, at most) |
| `COSMO_RLIMIT_NPROC` | processes with the child's real uid, counting the child | `spawn`: `-EAGAIN` | one for every 256 KiB of memory, 128 at least and 32,768 at most |
| `COSMO_RLIMIT_VMEM` | guest memory per VM created by the process | `vm_mem`: `-ENOMEM` (the VM records the cap at creation) | 512 MiB (`COSMO_HV_VM_MEM_MAX`) |
| `COSMO_RLIMIT_NICE` | how far its nice value may be lowered without `PRIV_PROC`: to 20 minus this (Linux's `RLIMIT_NICE`; `docs/kernel/process/design.md`, "Nice values") | `setpriority`: `-EACCES` | 0 (no lowering) |

`COSMO_RLIM_INFINITY` (`~0`) disables a limit. `setrlimit` may lower a
limit freely and raise one only with privilege (`-EPERM` otherwise);
there is no separate soft and hard value but for the open files: the Linux
personality reports `rlim_max == rlim_cur` and refuses a `rlim_max` above
the current value from an unprivileged caller. Open files have both,
because programs count on them: `select` cannot name a descriptor past
1,023, so the limit starts there, and a server raises it to the maximum it
reads (`nofile_max` in `struct rlimits`). The native `setrlimit` sets both
to its one value, so what a parent lowers for its child stays lowered. Limits apply to privileged processes too;
root raises its own when it needs to. Native calls `SYS_getrlimit` (56)
and `SYS_setrlimit` (57); Linux `getrlimit`, `setrlimit` and
`prlimit64` (self only) map `RLIMIT_AS`, `RLIMIT_RSS` (→ `MEM`),
`RLIMIT_NOFILE`, `RLIMIT_NPROC` and `RLIMIT_NICE`; every other Linux resource reads as
infinity and accepts only infinity.

The starting values (`rlimits_initial`, `kernel/process/limits.cee`) follow
the machine's memory: a program meets the machine before it meets a limit,
and one process alone cannot take all of it.

Where the numbers live: the address-space limits are copied into the
process's `vm_space` (`limit_mapped_pages`, `limit_anon_pages`) when the
space is created and whenever `setrlimit` changes them, so the VMM
enforces them without knowing about processes; `mapped_pages` counts the
pages of every region (split and merge leave it unchanged). The handle
limit is copied into the handle table (`limit`). The VM limit is read
at `vm_create` into `vm->mem_limit`. `NPROC` is counted at spawn under
the process-table lock: processes whose `cred.ruid` equals the child's,
plus one.

What the memory limit does to a running process: a demand-zero fault
that would exceed `MEM` is treated exactly like an allocation failure,
which milestone 5 made a clean outcome (the process dies with the fault
status; a system call returns `-EFAULT`). The ELF loader's populated
segments count against `MEM` page by page, so an executable whose
`p_memsz` sum exceeds the limit fails to load with `-ENOMEM` after
unwinding what it populated (finding #12's "unbounded `p_memsz`", the
allocation part).

## 3. ramfs and page-cache caps

**ramfs** (`/`, `/tmp`, `/dev`): every mount has a page budget
(`mount.cache_limit_pages`, `RAMFS_MAX_PAGES` = 16 384 pages = 64 MiB for
ramfs; 0 for filesystems with a backing store); the page cache counts
the pages it holds per mount (`mount.cache_pages`) and a miss that would
exceed the budget is `-ENOSPC`. A ramfs page is the file's only copy, so
ramfs mounts are marked `MOUNT_CACHE_IS_STORE` and their pages are never
reclaimed. The per-file cap (`RAMFS_MAX_FILE`, 64 MiB) stays.

**The page cache as a whole**: a global limit (`pagecache_limit_pages`,
a quarter of the buddy's pages at boot; `sysctl vm.cache_limit`,
`vm.cache_pages`) and a reclaim path. Clean pages of reclaimable mounts that no user mapping holds (the file-regions unit: a mapped frame is skipped, `pinned_skips`)
sit on one global LRU (most recently inserted or written back at the
head); a page leaves the LRU when it is dirtied or freed and returns
when `pagecache_sync` cleans it. Before a read, write or page get/put
takes a vnode's cache lock, `pagecache_reclaim_if_needed` checks the
global count and, while it is at or above the limit, evicts from the
tail: take a reference on the victim's vnode (`kobject_tryget`; a vnode
already on its way out is skipped), lock its cache with `mutex_trylock`
(a busy vnode is skipped; nothing waits on a lock while holding another
of the same class), re-check that the entry is still clean and on the
LRU, remove it. Up to 32 pages per call, or until the count is under
the limit. Dirty pages are never reclaimed here: the filesystem
transaction engine (milestone 7) brings writeback and dirty thresholds;
until then a cache full of dirty pages may exceed the limit (a soft cap,
recorded in `invariants.md`). Reading a large cosmofs file no longer pins
every page until the last close (finding #24).

## 4. What this is not

No namespaces, no per-handle rights beyond READ/WRITE, no rights
reduction on `dup`, no per-uid aggregate memory
accounting (limits are per process; a user with many processes is
bounded by `NPROC × MEM`). Each is a future subsystem with this
milestone's `struct rlimits`, `SETCRED` and the single privilege
predicate as its seams.

## 5. Hardening

What the CPU is asked to enforce, and where it is proved
(`docs/audit/next-subsystem-hardening.md`):

- **The guard on kernel access to user memory.** Every deliberate
  kernel access to user memory is inside `arch_user_access_begin/end`
  (`stac`/`clac` with SMAP; `msr pan, #0/#1` with PAN); the raw copy's
  contract requires it. On QEMU's default CPU models the bracket is a
  no-op, so the guard boot (`make test-guard`) runs the image on a model
  with SMAP/SMEP/UMIP or PAN, where `uaccess-guard` asserts that an
  unbracketed read of a mapped user page faults and a bracketed one
  succeeds, and `arch_user_guard_present` says which kind of boot this
  is. The four ASID tests were the first unbracketed accesses it found.
- **The boot says so.** `hardening: x86-64: nx smep smap umip` /
  `hardening: aarch64: pan wxn` at `INFO` in every build, read from
  `CR4` / `SCTLR_EL1`; `hardening: absent: …` at `WARN` names what is
  off and, when the guard itself is missing, says `kernel access to user
  memory is unguarded`. The guard boot requires the first and forbids
  the second; the control boot carries the `WARN`.
- **UMIP.** Set where present; `init --trap umip` executes `sgdt` from
  user mode and reports `usertest: umip: enforced` (killed by SIGSEGV)
  or `absent` (it ran); the x86-64 guard boot requires `enforced`.
  SMEP is set and logged and not exercised: its test would be the
  kernel jumping to user memory, a fetch the exception table cannot fix
  up.
- **WXN.** `SCTLR_EL1.WXN` on every AArch64 CPU from the kernel's own
  tables on (`docs/kernel/arch/aarch64/design.md`, "MMU"); `make
  test-wxn` executes a deliberate W+X page and requires the panic.
- **Unknown flag bits.** The native ABI's `mmap`, `mount`, `umount` and
  `open` return `-EINVAL` for a flag bit they do not define
  (`docs/kernel/syscall/api.md`), so a program can probe for a flag and
  a future flag is never silently dropped; `wait` already did. The
  Linux personality keeps Linux's rule, which is to ignore them.
- **The stack protector** (BUILD-1, 2026-10-27). The kernel and its
  modules build with `-fstack-protector-strong`: every function with a
  local array or an address-taken local keeps a canary beside its saved
  frame pointer and return address and checks it at its return;
  `__stack_chk_fail` panics (`stack-protector: a stack canary was
  overwritten`), so an overrun of a local buffer stops at that function's
  return instead of reaching a corrupted return address.
  - **Per thread.** The canary is read from this CPU's per-CPU block
    (`struct percpu`'s `stack_canary`, offset 24: `%gs:24` on x86-64,
    `[SP_EL0 + 24]` on AArch64), and each thread's own canary
    (`thread->stack_canary`, drawn from the pool at `thread_alloc`, its low
    byte zero) is put there when it is switched in (`schedule_internal`,
    `sched_start_cpu`). A canary never changes under a thread's live
    frames: thread 0 (kmain) keeps the boot context's, drawn from the cycle
    counter before the pool exists (`percpu_init_boot`), and an AP's
    bring-up frames use one drawn when its block is made.
  - **The registers.** x86-64's segment-relative guard
    (`-mstack-protector-guard=tls`, `%gs`) is one LLVM honours only for
    targets with a TLS guard slot, so the kernel and modules compile for
    `x86_64-unknown-linux-gnu` (`KERNEL_CC_TARGET`, as Linux's own kernel
    does; `-ffreestanding`; nothing in the tree tests `__linux__`); on
    `x86_64-unknown-none` LLVM uses one global guard. AArch64's
    (`-mstack-protector-guard=sysreg`) takes only `SP_EL0`, which the
    kernel, running on `SP_EL1`, points at the per-CPU block: at
    `arch_percpu_install`, and at every entry from EL0 after the user's
    `SP_EL0` is saved in the frame (`vectors.S`), the return putting the
    user's back. The EL2 world switch saves and restores it with the rest of
    EL1's state.
  - **Before the block.** A function that runs, or keeps a frame live,
    before its CPU's per-CPU block is installed is `__no_stack_protector`:
    `x86_start`, `x86_ap_entry`, `aarch64_start`, `aarch64_ap_entry`,
    `gdt_init`, `gdt_init_cpu`, `idt_load`, `arch_console_early_init`,
    `percpu_init_boot`, `percpu_get`, `arch_percpu_install`, and
    `__stack_chk_fail` itself. The loader and user space keep
    `-fno-stack-protector`.
  - **Test:** `make test-stackprot` (CI, both architectures): a
    `CRASH_TEST=4` kernel overruns a stack buffer on purpose and the
    harness requires the stack protector's panic.
- **Not done, and named:** UAO, E0PD, BTI and PAC are unused; an SError
  from EL0 still panics (no deterministic trigger under TCG); what the
  processor's speculation still leaves open is in
  [speculation.md](speculation.md).

## 5b. Signed programs

Verified boot ends at the boot archive. What an installed system runs comes from its disk, and
whoever can write to that, root through a hole in some program or somebody with the disk in their hands,
could leave a changed program there for good. With `programs=signed` on the kernel's command
line a file runs only when it is what somebody the kernel trusts has signed
(`kernel/security/programs.cee`). It is off until the machine's owner asks for it
([the loader's side](../../boot/design.md), "Signed programs").

**What is known.** A *list* is a text with a `file: PATH MODE SIZE SHA512` line for each file, and
the 88-byte signature that modules have (`modsig_check`, the kernel's own key ring). The
system's is the member `programs` of the boot archive, which the build makes
(`scripts/mkbootarchive.py --list-key`), and every package's manifest is one
([packages](../../pkg/design.md), "The signed list"). Of each file the kernel keeps the first half of its SHA-512, in one
hash table. The path is not compared: a signed program is the same program
wherever it stands. A line `floor: N` is the security version of the system whose files
these are, and a list below the running kernel's is refused, as that kernel would be.

**Who brings them.** The kernel reads its own system's from the boot archive before init runs.
The rest come through `/dev/programs` (0200, `PRIV_SYS_ADMIN`): a program writes a list, and the write
that brings the end of the signature answers for the whole, `-EKEYREJECTED`, `-ENOKEY` or
`-EINVAL` when it is refused. init writes those that it finds in the installed root's
`/var/lib/programs`, `pkg` and `cosmo-upgrade` each new one before its files are in place. A list only ever
adds, so bringing one needs no trust in who does. The bounds are 4 MiB to a list and 2^20 files.

**When a file is looked at.**

| What | Where | What a refusal is |
|---|---|---|
| a program, and its dynamic loader | `read_executable_named` (`programs_check`), for the native calls and Linux's | `-EACCES` |
| a script that is started by its own name | the same: the script itself is looked at, and then its interpreter | `-EACCES` |
| a file mapped to be run, as every shared library is | `map_file` (`programs_map`) | `-EACCES` |

The log names the file, or says `a library`, and `kernel.programs` counts.

**What was looked at is what runs.** Hashing a file for every start would be slow, and proves
nothing about the bytes that are mapped a moment later. So the page cache's record of a file
(`struct pagecache`) counts its changes (`changes`), and says whether the file, as it is, was found
in a list (`known`). A write, a truncation and a mapping that can write count, and take `known`
away; the next start looks again. The loader of programs compares the count from before it read the file with the
one after (`programs_same`). A mapping to run from is made only of a file that is `known` at the moment
when the mapping is put on the file's list (`programs_link`, under the same lock as a write's
check), and from then on the file is busy, as a running program's text always was: a
write is `-ETXTBSY`. A file that somebody can write to through a mapping, or that is a virtual machine's memory,
is busy the other way round and does not start; becoming a machine's memory counts as a change, since what its guest
writes nobody sees. A write counts itself before it is made, so the count is read with the file's size under the lock
that a write holds for both. A mapping that was not made to be run from never becomes
one: `mprotect` is held to that.

**What it costs.** Off: a test of one flag. On: a file's bytes go through SHA-512 once after each
change and each time its cache was dropped whole, at some hundreds of megabytes a second.

**What it does not do.**

- Memory that a program fills itself and then runs is not looked at. A JIT compiler does that,
  and so can a program that is made to. This keeps files out, not an attacker who already runs code from
  making more of it.
- What an interpreter *reads* is data to the kernel: `sh FILE`, a Python module. The scripts that
  start the system and its services are looked at by those who start them
  ([userland](../../userland/design.md), "The scripts that start the system"), with a mapping to run from that nothing
  jumps into: it asks the kernel's question, and keeps the file from being written to while it stands.
- Programs of a container's ordinary image, and what `cc` makes here, are in no list and do not run.
- A package signed only by a key that was added to `/etc/pkg/keys` installs, and does not run:
  that file is on the disk that is not trusted. The kernel's keys are those it was built with.
- An older package's list stays good, as its signature does. Only the system's own has a floor.
- A disk that answers with other bytes when a page is read again is believed. An encrypted
  root authenticates its blocks ([the guide](../../guide/encrypted-root.md)).

## 6. Randomness

Milestone M1 of the [1.0 roadmap](../../roadmap-1.0.md). Until M1 the
pool (`kernel/core/random.c`) was seeded from the clock and a stack
address, counted credited bits in `random_entropy_bits()` and never
consulted the count: `random_get_bytes` served a key, a `getrandom` and a
TCP port from the same unseeded state, and inputs were hashed straight
into the output state, so a caller watching outputs while entropy
trickled in could guess each small addition (a "premature next").

### The seeded state

The pool is **seeded** once at least **256 credited bits** have been
collected into the input pool and moved into the output key in one
reseed. Seeded is sticky: nothing unseeds it. Credit comes only from
these sources, each credited at a stated fraction of what it delivers,
and only for a read that reported success:

| Source | Where | Credit |
|---|---|---|
| x86-64 `RDSEED` (`CPUID.(7,0):EBX[18]`) | `kernel/arch/x86_64/rng.c` | 32 bits per successful 64-bit read (`CF=1`) |
| x86-64 `RDRAND` (`CPUID.1:ECX[30]`) | same | 4 bits per successful 64-bit read (`CF=1`) |
| AArch64 `RNDRRS` (`ID_AA64ISAR0_EL1.RNDR` ≥ 1) | `kernel/arch/aarch64/rng.c` | 32 bits per successful read (`NZCV` = `0000`) |
| AArch64 `RNDR` (same field) | same | 4 bits per successful read (`NZCV` = `0000`) |
| virtio-rng (`drivers/virtio/virtio_rng.c`) | `random_add_entropy` | 4 bits per byte the device wrote |
| the firmware's seed (`EFI_RNG_PROTOCOL`, boot protocol v10) | `random_init` | 4 bits per byte, 256 for its 64 bytes; none with `random.firmware=off` |
| timing jitter (`kernel/core/jitter.cee`), only when the CPU credited nothing and there is no firmware seed | `random_init` | per batch of 1024 samples, `1024 × min(H, 1) / 8` bits, H the lower of the batch's two min-entropy estimates per sample; 0 for a batch that fails its health test or estimates under 1/16 bit; none with `random.jitter=off` |

The fractions are the conservative part. The reseeding sources
(`RDSEED`, `RNDRRS`) are conditioned entropy and are credited half their
width. The DRBG outputs (`RDRAND`, `RNDR`) are expansions of a seed the
CPU reseeds on its own schedule, so one of them is credited a sixteenth.
virtio-rng is the host's `/dev/urandom` across a device the guest cannot
inspect; it is credited half. The firmware's seed is the same kind of
thing -- the platform's or the host's generator behind an interface the
kernel cannot inspect -- and is credited the same. A failed hardware read (`CF=0`; `Z=1` on
AArch64, which also returns 0) is retried up to ten times and is never
credited or mixed. The clock, the stack address, the cycle counter and
self-test input are mixed and never credited.

`random_init` takes the firmware's seed, then asks the CPU. When
`RDSEED`/`RNDRRS` work it takes 16 reads (512 bits credited); otherwise it
falls back to 128 DRBG reads; a boot on such a CPU, or on firmware with
`EFI_RNG_PROTOCOL` (QEMU's OVMF and AAVMF when they have a virtio-rng or
the CPU instructions), is seeded before any driver loads. With neither,
it collects timing jitter (below) until the pool seeds or 128 batches
pass; an entropy device that loads later still adds to the pool, and
virtio-rng's driver feeds 4096 bytes when it loads.

### Health tests

A source that broke still delivers: processors have shipped whose `RDRAND` gave
the same number for ever and set `CF`. So the bytes of every source credited by
a table line above, but for the jitter, which has its own, go through NIST SP
800-90B's two continuous tests (§4.4) before they are credited
(`kernel/core/entropy_health.cee`):

| Test | Fails at |
|---|---|
| repetition count | the same byte 11 times in a row, or the same 64-bit word 3 times |
| adaptive proportion | a window's first byte 78 times in its 512 bytes |

They are set for a source with 4 bits in each byte, the most that any is
credited, and for a false alarm in 2^40 tests.

- An instruction and an entropy device first show 1024 bytes that pass. These
  are mixed in and not credited, which costs a boot 128 more reads.
- The firmware's seed is given once, so it is looked at on its own.
- A source that fails is not credited again until the next boot. Its bytes are
  still mixed. The log says so once: `random: rdseed failed its health test: it
  repeats itself, and is credited nothing until the next boot`.
- With `RDSEED` out, `RDRAND` is asked, and the other way round; with neither
  credited and no firmware seed, the jitter.

What they do not see is a source that is predictable without repeating itself.
No test on the bytes can.

### Timing jitter

Until v1.0.2 there was no jitter source, by the M1 decision: every
machine CosmoOS was tested on had a CPU instruction or a virtio-rng.
Parallels Desktop on Apple Silicon has neither, nor a firmware
`EFI_RNG_PROTOCOL`, so its pool never seeded and ssh could not make a
host key. The owner chose a jitter source of last resort (2026-10-13).

**What is sampled.** `jitter_sample` times 1024 runs of a short workload
on the monotonic counter (`arch_clock_read`: the TSC, the AArch64 system
counter). The workload takes 256 steps through a 64 KiB buffer with a stride taken from the
previous run's time and stores into it, so cache and TLB state differ
run to run; interrupts, the memory system and, under a hypervisor, the
host's scheduling make the time vary. Each run's raw time difference is
absorbed; its low byte is what is estimated.

**How much it is credited.** Per batch, two SP 800-90B estimates of
min-entropy per sample, and H is the lower:
- the most-common-value estimate (§6.3.1, the 99% upper bound on the
  commonest value's probability), which sees how widely the values
  spread but not their order;
- the lag-prediction estimate (§6.3.8, lags 1 to 256), which predicts each
  sample to repeat the one at the lag that has predicted best so far and
  takes the lower of a global figure (the 99% upper bound on the rate of
  correct predictions) and a local one from the longest run of them
  (`log2(n) / (run + 1)`). A cycle or other repeating pattern, which the
  histogram would call several bits, scores near 0 here.

A batch is credited
`1024 × min(H, 1) / 8` bits: never more than one bit per sample whatever
the estimate (it measures the samples' spread, not how much of it an
observer of the machine could predict), and an eighth of that. So a
batch earns at most 128 bits and the pool needs at least two. A batch
that fails the repetition count test (one value 32 times in a row, the
run carried from one batch into the next) or estimates under 1/16 bit
per sample is absorbed but not credited. The
estimator and the health test are pure functions, host-tested
(`tests/host/test_jitter.c`).

**When it runs.** Only in `random_init`, only when the CPU credited
nothing -- it has no random instruction, every read of one failed, or it failed
its health test --
and there is no firmware seed, and not with `random.jitter=off`. It is not a background
source: once seeded, reseeding is the CPU's or the devices' job, as
before. It logs `random: jitter source: N batches of 1024 samples in T ms,
B bits credited, R batches refused, lowest estimate H bits per sample`.

### The construction

SHA-512 is kept: the kernel already carries it for module signatures
(`crypto.h`), it has no known weakness that matters at this use, and a
second primitive would be a second thing to get right. The state is two
64-byte values and a counter:

- **The input pool** `pool`: every input is absorbed as
  `pool = SHA-512(pool || input)`, and its credit is added to
  `pool_bits` (capped at 512). Inputs never touch the output key
  directly; that is what closes the premature-next window.
- **The output key** `key` and a 64-bit `counter`: block *i* of a request
  is `SHA-512(key || counter)`, the counter incrementing per block.
- **Reseed:** `key = SHA-512(key || pool || "reseed")`, then
  `pool = SHA-512(pool || "drained")`, `pool_bits = 0`. It happens when
  `pool_bits` reaches 256: at once while unseeded (that reseed is the
  transition to seeded), and after seeding at the first request at least
  60 s after the previous reseed. Before that check a seeded pool draws a
  fresh 256-bit CPU sample, when the CPU has a source, so a long-running
  system keeps reseeding without a device.

**Forward secrecy.** At the end of every request the key is ratcheted,
`key = SHA-512(key || counter || "ratchet")`, under the same lock hold
that produced the output, and the stack copies of blocks are wiped. A
compromise of the state after a request reveals nothing about that
request's output or any earlier one: recovering them needs a SHA-512
preimage. A compromise is recovered from at the next reseed that brings
256 bits the attacker did not see.

**Before seeding** the key holds only the uncredited boot input (clock,
cycle counter, a stack address) and each request additionally mixes the
cycle counter into it. Such output is distinct between requests and
boots in practice and is predictable in principle; it is served only to
callers that declared they accept that (below).

### Who may draw before seeding

`random_get_bytes` itself never blocks and never fails, as before. The
rule is in the callers: a caller is **must-be-seeded** when a predictable
value would be a secret an attacker can recompute, and **may-be-early**
when it is a hint against off-path guessing or a uniqueness tag. A
must-be-seeded caller asks `random_ready()` or waits with
`random_wait_ready()` first; seeded is sticky, so a draw after either
says yes is a draw from a seeded pool.

| Caller | Class | Behaviour while unseeded | Reason |
|---|---|---|---|
| `getrandom` default and `GRND_RANDOM` (`lx_getrandom`) | must-be-seeded | blocks (killable); `GRND_NONBLOCK` returns `-EAGAIN` | Linux's contract: user space generates keys from it |
| `getrandom(GRND_INSECURE)` | may-be-early | returns bytes | Linux's contract: never blocks, not for keys |
| cosmofs master key (`cosmofs_format_encrypted` → `format_at`) | must-be-seeded | `cfs_need_seeded` waits up to 5 s, then `-EAGAIN` before anything is written | it is the key every file key derives from |
| cosmofs key-block salt (`cfs_keys_write`, `cfs_keys_rotate`) | must-be-seeded | reached only from a seeded `format_at` or with a loaded key | a predictable salt lets an attacker precompute the passphrase search |
| cosmofs block nonces (`cfs_block_nonce`) | must-be-seeded | a key is only loaded (`cfs_keys_load`) when seeded: waits up to 5 s, then `-EAGAIN`; a mount with the firmware key then stays locked (metadata only) | a repeated ChaCha20 (key, nonce) pair gives away the xor of two plaintexts |
| `AT_RANDOM` (`process.c`, 16 bytes at exec) | must-be-seeded by purpose | exec does not wait (Linux semantics); the boot waits for seeding before the first user process | musl seeds its stack-protector canary and pointer guard from it |
| cosmofs pool UUID (`format_at`) | may-be-early | drawn | an identity, not a secret: it needs only to differ |
| user-space ASLR (`image_build`: stack top, initial stack offset, mmap base, PIE bias; `linux_process_init`: break) | may-be-early | drawn at every spawn and exec | defence in depth; the boot waits for seeding before the first user process, as for `AT_RANDOM`, and a process started earlier is the kernel's own (docs/kernel/process/design.md §4a) |
| TCP initial sequence numbers (`tcp.c`) | may-be-early | drawn | RFC 6528 unpredictability against off-path guessing; defence in depth, as in Linux |
| TCP SYN-cookie secret (`tcp_init`, `cookie_secret`) | drawn again once seeded | drawn at network start, then once more by the first cookie made or checked after the pool seeds (NET-6) | on a device-only pool the first draw precedes seeding; the second makes the secret the boot keeps unpredictable. A cookie made under the first fails its check and the peer's handshake starts over (`net-syncookie-seeded`) |
| ephemeral port starts (`tcp.c`, `udp.c`), tap port (`tapsvc.c`) | may-be-early | drawn | RFC 6056 port randomisation is a hint, not a secret |
| self-tests (`devtest.c`) | test | drawn | |

**`AT_RANDOM` and the boot wait.** Linux's `execve` never waits for
entropy, and making it wait would change a system call's documented
behaviour. Instead the boot waits: after the boot modules load, and
before the self-tests and the first user process, `random_boot_wait()`
waits up to **5 s** for the pool to seed. On every configuration with a
source the pool is seeded by then, so every `AT_RANDOM` a user process
sees is drawn from a seeded pool. When the wait expires the boot logs
the `WARN` below and continues; user space then runs with `AT_RANDOM`
from the unseeded pool, as Linux would, and the warning is the record.

### Interfaces

- `bool random_ready(void)`: the non-blocking query (an acquire load).
- `int random_wait_ready(uint64_t timeout_ns)`: wait until seeded;
  `RANDOM_WAIT_FOREVER` for no bound. 0, `-ETIMEDOUT`, or `-EINTR` when
  the calling process has a deliverable signal or is being killed (the
  killable waits of `wait.h`).
- `RANDOM_KEYGEN_WAIT_NS` (5 s): the bound kernel key generation waits.
- `void random_boot_wait(void)`: the boot's wait and its log line.

None is exported to modules: no module generates keys, and the module
ABI's entropy surface (`random_add_entropy`, `random_get_bytes`,
`random_u64`, `random_entropy_bits`) keeps its meaning. The module ABI
version does not change.

### `getrandom`

| Flags | Seeded | Unseeded |
|---|---|---|
| 0 or `GRND_RANDOM` | bytes | blocks until seeded; `-EINTR` on a signal |
| `GRND_NONBLOCK` (with or without `GRND_RANDOM`) | bytes | `-EAGAIN` |
| `GRND_INSECURE` (with or without `GRND_NONBLOCK`) | bytes | bytes |
| `GRND_INSECURE` with `GRND_RANDOM`, or any bit outside the three | `-EINVAL` | `-EINVAL` |

The wait comes before the length is looked at, as in Linux, so a
zero-length blocking call is a readiness wait. Lengths above 256 KiB are
still truncated to 256 KiB per call.

### What the boot says

- `random: cpu source: rdseed rdrand` (x86-64), `rndrrs rndr`
  (AArch64), or `none`, at `INFO`, from `random_init`.
- `random: firmware seed: 64 bytes` (or `..., ignored (random.firmware=off)`)
  and the jitter source's line above, at `INFO`, from `random_init`.
- `random: pool seeded after N ms: B bits credited (cpu C, firmware F,
  jitter J, devices D)` at
  `INFO`, once, from whichever input completed the reseed (the time is
  since `random_init`).
- `random: pool not seeded 5 s after the boot modules loaded: getrandom
  blocks, GRND_NONBLOCK returns EAGAIN, encrypted pools cannot be
  created` at `WARN`, once, from `random_boot_wait`.

### Boot configurations that prove it

The ordinary boots carry a virtio-rng on CPU models without a random
instruction (`qemu64`, `cortex-a72`); the firmware offers
`EFI_RNG_PROTOCOL` over it, so they are the firmware-seeded
configuration. The harness requires the seeded line naming the firmware
and forbids the `WARN`. `make test-entropy` adds boots of the same
image, each with one source (testing.md): no virtio-rng, the default CPU
model and `random.jitter=off` -- no source at all, which must show the
unseeded behaviour and still complete; on AArch64 the same without
`random.jitter=off`, which the jitter source must seed (not on x86-64,
where QEMU's TCG makes the timings, in some boots, regular enough that
every batch is refused -- 128 of 128 in one of four debug boots -- which
is the estimator working); a CPU model with
the random instructions and `random.firmware=off` (OVMF and AAVMF offer
those instructions as `EFI_RNG_PROTOCOL` too), which must seed from the
CPU alone; and the virtio-rng
with `random.firmware=off random.jitter=off`, which must seed from the
device.

## 7. What WPA2 is built from

Wi-Fi's security is the standard's choice, not ours (IEEE 802.11-2020,
clause 12): a network's key is PBKDF2-HMAC-SHA1 of its passphrase, the
session's keys are HMAC-SHA1 used as a PRF, the key messages are signed
with HMAC-SHA1 and carry the group's key under the AES key wrap, and each
frame is protected by AES-128 in CCM. So the kernel has SHA-1 and AES for
that and for nothing else (`kernel/security/sha1.cee`, `aes.cee`; api.md).
Everything of CosmoOS's own design keeps what it had: SHA-512 and Ed25519
for signatures, BLAKE2b and ChaCha20-Poly1305 for storage.

- **SHA-1** is broken for collisions. None of WPA2's uses rests on that:
  HMAC and PBKDF2 need a preimage or the key.
- **AES in software** is usually either slow or a look-up in a table by a
  secret byte, whose time tells the byte to whoever shares the cache,
  which is why storage does not use it (`chacha20.h`). `aes.cee` is
  neither: it is bit-sliced. A block's sixteen bytes are eight rows of
  bits, row *j* holding bit *j* of each byte, so each step is the same
  ands and xors for all sixteen at once, and the S-box is what it is
  defined as: the inverse in GF(2^8), x^254 by four multiplications and
  seven squarings of the rows, then the affine map. A 32-bit word holds
  two blocks' rows, and CCM has two blocks to do for every sixteen bytes,
  the counter's and the MAC's. It does about 40 Mb/s on one core of the
  machine the tests ran on, which the first Wi-Fi rates do not reach.
- **Keys are wiped** by the functions that finish with them (`sha1_final`,
  `hmac_sha1_final`, `aes128_wipe`), and the working copies on the stack
  before each function returns.
