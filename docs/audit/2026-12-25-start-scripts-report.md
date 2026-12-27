# The scripts that start the system are signed too

2026-12-25, branch `start-scripts`. Backlog SEC-1 closed; the second of the two steps the owner
chose, after [signed programs](2026-12-25-program-check-report.md).

## Before and after

With `cosmo-programs signed`, a changed program did not run, and a changed `/etc/rc` still did, with every
privilege, by a shell that is signed.

| Changed | Now, with the setting |
|---|---|
| `/etc/rc` | `init: /etc/rc does not run: it is in no signed list` |
| `/sbin/cosmo-console` | the console is the login alone |
| a file in `/etc/svc`, or one that was added | `svc: /etc/svc/mine: it is in no signed list` |
| the script that a service is | `svc: dropbear: not started: /etc/dropbear/start: it is in no signed list` |

Without the setting nothing changes.

## How it is done

[The design](../userland/design.md), "The scripts that start the system". There is no new call: the
kernel already refuses to map a file to be run that is in no list, and keeps one that is mapped
so from being written to. A program that is about to have a script run maps it, and lets go of it when it looks at the next.
The shell is given that file by its descriptor, not its name.

**Found in review (2026-12-27)**, both by GitHub's reviewer:

- A service's script was looked at once and then opened by its name at each start. Whoever gave another file that name
  had it run when the service was started again. Its definition, `/etc/rc` and the console's session had the same gap for
  the moment between the look and the open.
- `/etc/rc` runs `/etc/rc.test` when `/boot/tests` is there too, as on a test image. Both can be made on an installed system.
  With the setting it does not run at all.

**Why not every script.** The shell could ask for each file it is given, as Linux's newest kernels let an
interpreter do. `sh -c` and a pipe would go past that, so it would say more than it holds.
What was wanted is that nothing left behind on the disk runs at the next start.

## Validation

- `make test-programs`: the services at a signed start, every one of these files changed before another, the ssh server
  started again after its script was replaced, and an `/etc/rc.test` left behind. The last two fail with the first version.

- Whole boots with four CPUs under QEMU: x86-64 230.8 s, ARM64 302.0 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `make test-programs` on both architectures.
- The analyser has nothing new to say on either architecture.

## Gaps

- `crond`'s tables, `/etc/profile` and root's dot files are read as before. What they start must be signed.
- A definition of one's own has to come in a signed package.
