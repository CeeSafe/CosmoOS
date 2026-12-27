# Control groups

What a set of processes may use together: memory, processor time and
number. `kernel/process/cgroup.cee` has the groups, and
`kernel-services/filesystem/cgroupfs/cgroupfs.cee` the files a program
sees them by, which are Linux's `cgroup2`. Added on 2026-12-24
(`container-limits`; backlog SEC-10).

## The tree

The groups are a tree and every process is in one. The root, group 0, has
no limits and nothing is counted for it, so a system that makes no groups
pays one test of a word of the thread at a frame, at a switch and at the
end of a call. What a process uses is counted for its group and every one
above, and a limit holds for all that is below it.

A child starts in the group of the thread that makes it. A process is
moved whole: its threads are always in one group (Linux's *threaded*
groups are not offered). What it used before stays counted where it was
used.

A group's record is never freed. A frame names its group by a number, and
is given back anywhere, long after the group's directory went; the record
is used again for a new group once no frame, no page in swap and no open
file names it, and none of the records of groups that were in it is left:
from the directory of a removed group `..` leads where it did. There are
4096 of them at most, 32 deep, and the last 512 are for the machine's own
namespace: a container cannot use them all up, neither with groups nor with
removed ones that a page of its own still names. `cgroup.max.descendants`
and `cgroup.max.depth` set less for a group.

One spin lock, the last of any, holds the tree, the counts of processes
and the processor time; the scheduler takes it under a run queue's. The
counts of memory are atomics beside it.

## Memory

A frame is counted once, for the group of whoever first touched it:

- a program's own pages: demand-zero, the copies after a fork, those read
  back from swap, a new program's stack, a virtual machine's memory;
- a page of a file that is only in memory: a ramfs or tmpfs, `memfd`,
  shared memory. It stays its writer's when the writer has ended.

Pages of a file on a disk are not counted, since they can be let go at
any time; nor is what the kernel itself allocates for a program (page
tables, handles, socket buffers), which Linux counts. The kernel's own
limits hold for these (`RLIMIT_*`, the per-process tables).

`struct page` has the group's number in a word that was free. The count is
raised by `pmm_alloc_pages(PMM_FLAGS_CHARGE)` and lowered when the frame
is freed, whoever does that.

A group at its limit gets no frame. The fault that wanted one then:

1. has pages of the program's own go to swap, if there is a disk for it
   and `memory.swap.max` allows;
2. otherwise ends the process below that limit with the most memory, waits
   for its memory, and goes on. When files in memory have it all, it is the
   program that asks. If the process's group, or one from there up to the
   limit, has `memory.oom.group` set, all of the highest such group ends.
   Each process is counted by its own group (`oom_kill`) and those above.

A group that is below its limit again when the fault comes to look, because
another program in it has let go of some, just tries again. A new program's
stack waits for place in the same way.

A write to a file in memory answers `ENOMEM` instead, and so do a mapping
that is to be there at once and a virtual machine's memory. A limit set below
what is in use ends nothing by itself: the next page that is wanted does.

A page that comes back when a disk is given up (`swapoff`) is counted for
the group that had it there, past its limit if need be.

## Processor time

**Weight.** The scheduler's fair level (`docs/kernel/scheduler/design.md`)
gives each thread of a processor time by its weight. A thread in a group
has its group's weight there, divided among the threads of the group that
run, and that again among the groups above: a group of a hundred threads
gets no more than a group of one, and one whose threads get nicer no less. A weight of 100 is that of one thread
with a nice value of 0 in no group. Weights are the machine's, not each
processor's: a group with one thread on each of four processors has a
quarter of its weight on each, where Linux moves the shares to where they
are used.

**Quota.** `cpu.max` is so much time in each period. A group that has used
it up stops until the next period, on each thread's way back to its
program and never inside the kernel, where it could hold what others wait
for. What it ran too long, by up to a tick on each processor, is taken off
the next period, so the average is exact.

The run time is counted at the switch, exactly; how it divides into user
and system time is the tick's sample, as for a process.

## Number

`pids.max` counts threads, as on Linux. One too many is refused with
`EAGAIN`. A process that is moved in is not refused.

## Stopping and ending

`cgroup.freeze` stops every thread of a group on its way back to its
program. The group *stands still*, and `cgroup.events` says `frozen 1`,
once none of its threads runs or is ready to: one that sleeps in the
kernel does not have to be woken for it. That may happen in the scheduler,
where nobody can be told, so while a group that is to stop does not stand
still yet a kernel thread looks at it every few milliseconds, and tells
whoever watches the file, of that group and of those in it. A thread whose
process ends, or makes way for another's `exec`, does not stop.

`cgroup.kill` sends `SIGKILL` to all, stopped or not. Nothing starts in the
group meanwhile (`EAGAIN`), so what a process in it is just making is
either ended as well or never made.

## The files

`/etc/rc` mounts `cgroup2` on `/sys/fs/cgroup`. A directory is a group:
`mkdir` makes one, `rmdir` removes one that has no process and no group in
it. The files are a fixed list; those of a controller are there when the
parent's `cgroup.subtree_control` hands it on.

| File | |
|---|---|
| `cgroup.controllers` | the controllers this group has: `cpu memory pids` |
| `cgroup.subtree_control` | those it hands on: written as `+cpu -memory` |
| `cgroup.procs`, `cgroup.threads` | who is in it, by the reader's numbers; a number written to `cgroup.procs` moves that process, 0 the writer |
| `cgroup.events` | `populated`, `frozen`; a watch (inotify) hears of a change |
| `cgroup.freeze`, `cgroup.kill` | 1 |
| `cgroup.max.descendants`, `cgroup.max.depth` | how many groups may be below, and how deep, or `max`; one too many is `EAGAIN` |
| `cgroup.stat`, `cgroup.type` | the groups below; `domain` |
| `cpu.max` | `max 100000`, or the quota and period in microseconds |
| `cpu.weight` | 1 to 10000 |
| `cpu.stat` | `usage_usec`, `user_usec`, `system_usec`, and what `cpu.max` did |
| `memory.max`, `memory.swap.max` | bytes (`K`, `M`, `G`, `T`) or `max` |
| `memory.current`, `memory.peak`, `memory.swap.current` | bytes |
| `memory.oom.group` | 1: all of the group ends when one would |
| `memory.events` | how often the limit was met, and what came of it; a watch hears of it, once however often in 10 ms |
| `memory.stat` | `anon`, `file`, `shmem` |
| `pids.max`, `pids.current`, `pids.peak`, `pids.events` | threads |

A file that says what is used cannot be written, whoever opened it
(`EINVAL`), and one that was open when its controller was taken away
answers `ENODEV`. A group cannot have the name of any of these files, also
where its controller is not there yet (`EEXIST`).

Linux's rule against competition holds: a group that hands controllers on
has no processes itself (`EBUSY` either way). Linux makes an exception for
`cpu` and `pids` alone, and this does not.

Not there: `cpuset` and `io`; `memory.min`, `.low`, `.high` and
`.reclaim`; the pressure files; `cpu.weight.nice`,
`cpu.max.burst`; `chown` of a group to another user (`EPERM`), for there
are no user namespaces (backlog SEC-22). cgroup v1 is not offered.

## Devices

There is no file for which devices a group may use, as there is none in
Linux's version 2: whoever starts a container writes a short program in the
instructions of Linux's `bpf(2)` and attaches it to the group. CosmoOS takes
that one kind of program (`BPF_PROG_TYPE_CGROUP_DEVICE`), in
`kernel/process/devfilter.cee`; the call is `compat/linux/lxbpf.cee`'s.

It is asked when a process of the group opens a device, for reading, writing
or both, and when one makes a node for a device
([device numbers](../../kernel-services/vfs/design.md)). The question is
what is wanted, whether the device is a disk, and its number. A group may
have eight programs, and all of its own and of the groups above it have to
say yes. An open file is not asked about again.

A program is checked before it is taken, so that running it is safe whatever
it holds: it may read the question, compute with registers and jump
forwards, and has to end with an end. There are no calls, no memory and no
jump back, so it ends after as many steps as it has instructions, 4,096 at
most. What an instruction does not use has to be zero: newer versions of the
instructions give those parts a meaning, and a filter read as something else
is worse than one refused. Whatever the check does not follow, such as a
number used as the question's address, is a no when it runs. Every other
kind of program, and maps, are `EINVAL`.

## Namespaces

`CLONE_NEWCGROUP` makes the group that the caller is in the top of the
tree: `/proc/PID/cgroup` and a mount of `cgroup2` start there. From inside,
that group's own limits cannot be written (`EPERM`; Linux's `nsdelegate`),
nor any file of a group outside through a mount that shows more, which
Linux allows. No process outside can be moved, and none inside to a group
outside (`ENOENT`). The namespace is known by its group, so two that start
at the same one are the same.

## Invariants

- **C1** A counted frame is taken off the group it was counted for, once,
  whoever frees it and wherever its processes have gone since.
- **C2** A group's count is the sum of its own and of those below it, and
  never above its limit but for what was there when the limit was set or a
  process moved in.
- **C3** No thread stops for its group with a lock held or inside the
  kernel.
- **C4** The load of a group is the weight of its threads that run or are
  ready, and of the groups in it that have any: a thread that sleeps, has
  ended or has been moved is in none.
- **C5** A record is used again only when no process, no frame, no page in
  swap and no node names it, which is asked again once whoever had read its
  number before is done.
- **C6** A device is opened, and a node for one made, only when every program
  of the process's group and of those above it says yes, and a program
  touches nothing but its own registers.

## Tests

`test_cgroup` (host) puts the counting against a model: groups made, moved
between, removed and used again in any order. `test_devfilter` (host) puts
60,000 random programs against a second reading of the instructions, written
apart: which are taken, and what each answers. `lxcgroup` (in the system)
is in `docs/compat/linux/testing.md`.
