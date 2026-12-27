# A container's limits

2026-12-24, branch `container-limits`. Backlog SEC-10 narrowed, SEC-24 opened.
The second of four steps to running ordinary containers, after its own view (`container-view`).

## Before and after

| | Before | After |
|---|---|---|
| Memory | a limit for each process (`RLIMIT_*`) | and one for a set of them, tmpfs files among it |
| Processor time | nice values | a share for a set, whatever it starts, and a most in each period |
| Number | a limit for each user | and one for a set |
| Stopping, ending | a signal to each process | all of a set, also what it starts meanwhile |
| `/sys/fs/cgroup` | an empty directory | Linux's `cgroup2` |
| `/proc/PID/cgroup`, `CLONE_NEWCGROUP` | not there, `EINVAL` | as on Linux |

## How it is done

[Control groups](../kernel/process/cgroups.md) has it all: what is counted
and when, what a limit does, the files, and what is not there.

The kernel had nothing in the way: a frame's record had a free word for
its group, the fair level already divided a processor by weights, and a
fault that finds no memory already waited for swap.

What a system without groups pays: a test of a word of the thread at each
frame that a program gets, each time it is queued or charged, and at the
end of each call and each trap to its program.

## An independent reading

On 2026-12-26 the whole change was read by somebody who had not written it,
who found the following. None had shown in a test; each has one now, but
where it says otherwise.

| Found | Now |
|---|---|
| A write to a file that only tells (`memory.peak`), by root, stopped the machine | `EINVAL` |
| A program was ended by `SIGSEGV` when another in its group had let go of memory between its fault and the look at the limit | it tries again |
| Whoever chose what to end for memory read a process's memory while that could go | under the process's lock (by reading) |
| From inside a cgroup namespace a mount that shows more was a way out of its limits | `ENOENT`, for both ends of a move |
| A child that was being made while its group was ended lived on | not made, or ended |
| `swapoff` counted what it brought back for whoever ran it, and could walk a space that was gone | for the group that had it; no space is touched |
| A watch did not hear that a group stood still when its last thread stopped by waiting | a thread looks |
| `memory.oom.group` and `oom_kill` looked at the group with the limit alone | from the process's own up |
| A thread stopped for its group while its process ended or another of its threads ran `exec` | it goes |
| A group's number was read before the lock, and a record could be used again with a frame just counted for it | under the lock; asked again (the first by reading) |
| `..` from a removed group could lead to another | to where it did |
| One container could use up all groups, and each entry of a listing copied every name under the scheduler's lock | 512 are the machine's; `cgroup.max.*`; one copy |
| `execve` in a full group answered `ENOMEM` though pages could go | it waits as a fault does |
| A file that was open set a limit after its controller was taken away | `ENODEV` |

GitHub's reviewer found seven more on 2026-12-27, which `test_cgroup` and `lxcgroup` test:

| Found | Now |
|---|---|
| From inside a namespace the files of the groups above could be written through a mount from before, and so a container's limits taken away | `EPERM`; Linux allows it |
| A thread that touched a new page on its way out (`set_tid_address`) did so uncounted | for its process's group |
| Removed groups that a page still named were not among those that one container may have | they are |
| A group whose thread got nicer while it ran lost its share | the thread is weighed again |
| `clone` refused `CLONE_NEWCGROUP`, which `unshare` took | it takes it |
| A group could have the name of a controller's file, which hid it once that was there | `EEXIST` |
| `memory.events` changed without word to whoever watches it, unless something was ended | the thread that looks tells them |

## Validation

- `test_cgroup` (new, host): 60,000 random steps against a tree kept
  plainly (groups made, limited, removed and used again; processes and
  threads that start, move and end; frames and pages in swap), then who is
  ended at a limit, how one processor is divided among seven threads in
  three groups and none, and a quota over ten seconds.
- `test_swap`: a group at its limit, with a disk, without, and with
  `memory.swap.max` met; the slots counted are those in use after every
  round.
- `lxcgroup` (new), seven parts, in the system on both processors.
- `test-busybox` looked for a `sleep` that the shell had just started, and on a busy host found the shell's copy that was
  about to become one. It waits until it is one now.

- Whole boots with four CPUs under QEMU: x86-64 363.0 s, ARM64 332.6 s, with the time limits of the self-tests and of the boot doubled, because the host had become slower. CI has the usual limits.
- ARM64's first whole boot ran beside other virtual machines on a busy host, and one timed check (`net-tcp-nagle-peer`, how long a busy server's answer may take) failed there. Alone it passed.
- `test-busybox` on release images of both architectures, and the installed system's network and login test without its step on the internet.
- The analyser has nothing new to say on either architecture.

## Gaps

- What the kernel allocates for a program is not counted, weights are
  spread over the processors and not moved to where a group runs, and
  `memory.high`, `io` and `cpuset` are not there (SEC-24).
- A process is in one group with all its threads, and a group belongs to
  who made it: nothing is delegated to an unprivileged user (SEC-22).
- No network namespace yet, and no overlay filesystem: the next two steps.
