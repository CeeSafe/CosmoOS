# Only signed programs run, where that is asked for

2026-12-25, branch `program-check`. Backlog BOOT-4 closed; the first of two steps the
owner chose. The second is the scripts that start the system (SEC-1).

## Before and after

| | Before | After, with `cosmo-programs signed` |
|---|---|---|
| A program left on the disk | runs | `Permission denied`, and the log names it |
| A system program or library that was changed | runs, at every start from then on | does not run |
| A program of a signed package, a system upgrade | runs | runs |
| Taking the setting back | | somebody presses Y at the machine |

Without the setting nothing changes.

## How it is done

[The kernel's design, "Signed programs"](../kernel/security/design.md) and
[the loader's](../boot/design.md).

- **Why lists and not a hash tree over the root** (Linux's dm-verity). The root is one writable pool with
  packages, settings and data in it, and every package install would need a new signed tree. A list is
  what each package already has: its manifest.
- **Why the whole file is hashed**, not each page as it is read (fs-verity): it needs no change to the format on disk,
  and the page cache already knows when a file changes. The price is a program's first start after a boot.
- **Where the setting is kept.** On the disk it could be taken off with the disk's programs. The firmware's variable is out of
  reach of the running system, as the security floor is.

## Validation

- `make test-programs`, seven starts of one machine.
- `test_programs` on the host noticed 49 of 50 faults put in on purpose; the last, a digit's lower bound, changes nothing.
- The pull request's review found four ways past it, each fixed with its test: a file that was being appended to was
  looked at only as far as it had been; two writers of one open `/dev/programs` could change a list between its
  signature's check and its reading; a virtual machine's memory could be a file that was known; and a firmware variable
  that could not be read counted as the setting being off.
- Whole boots with four CPUs under QEMU: x86-64 242.4 s, ARM64 316.5 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- The analyser has nothing new to say on either architecture.

## Gaps

- Memory that a program fills itself and runs, and what an interpreter reads, are not looked at.
- An older signed package's list stays good.
- The first start of a large program after a boot takes the time of one SHA-512 over it.
