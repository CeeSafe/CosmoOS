# No way out of a chroot

2026-12-25, branch `walk-root`. Closes SEC-3 and SEC-12.

## Before and after

Before: a program closed in by `chroot` could name files outside. It had to be
walking a path at the moment when somebody outside moved the directory that the
walk stood on: the path's `..` then led up the tree outside and never met the
root. The walk was checked once, at its start.

A directory bound into a container had such a check at each `..` (since
`container-view`), with a moment left open: the count that says that something
has moved was raised only after the move, and a directory that was looked up
before a move and first used after it was taken for one inside.

After: neither is a way out. The walk is refused.

## How it is done

Two counts, of moves begun and of moves ended, over all mounts
([design](../kernel-services/vfs/design.md), "Binds"). `..` costs one more
look at a number for a walk that is confined, and nothing for one that is not.
Only when something has moved is the tree climbed to see whether the root is
still above, and a climb during which something else moved is made again.

Mounts that go to another place (`mount --move`, `pivot_root`) count as well.

## Supplementary groups

SEC-12 said that a login has no groups but its own. That was so before BusyBox
was the installed system's `login` and `su`, which read `/etc/group`. Checked in
the running system, and now by `make test-net-login`.

## Tests

- `test_vfs` ("moved away"): another process has its turn exactly while a walk
  stands on a directory, and moves it out of the root, out of a bind, or to
  another place inside. The walk is refused, or goes on from the new place.
  While something is on its way the walk waits, and gives up after a second.
- `lxtest`, on the running system: 5000 walks that stand in a directory for 30
  steps before they climb, while another process moves it out and in.
- `tools/walk-root-probe.py`, with `--old` for the escape.
- `test_vfs` ("followed"): links that lead to a file itself, as `/proc`'s do, which only the tests in the system had
  walked so far: a directory outside the root is refused, a file that is held open is not, and names, the limit of 40
  links and every way to fail. Of the 60 conditions of the walk that a link, a mount or a root decides, 53 are noticed
  when they are made false and 58 when they are made true.
- `test_vfs`'s digest moves by two calls that ask for a root before there is one.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 234.4 s, ARM64 277.2 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `make test-busybox` on both architectures.
- The analyser has nothing new to say on either architecture.
