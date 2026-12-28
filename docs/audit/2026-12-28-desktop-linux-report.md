# Linux programs in the desktop, and its start

2026-12-28, branch `desktop-linux`. The last part of backlog DRV-16, after the desktop
([report](2026-12-28-desktop-report.md)) and its programs ([report](2026-12-28-desktop-apps-report.md)).

## Before and after

Before, a Linux program with a window could open in the desktop if one knew how: it needs its distribution's
libraries at their places, the desktop's socket, and the variables that name it. The accent keys of the German and
the French keyboard did nothing in CosmoOS's own programs. The desktop was started by its name.

After:

- `linux-run FOLDER COMMAND` runs a command of a Linux distribution whose files are in a folder. It mounts the
  machine's `/dev`, `/proc`, `/sys` and `/tmp` there once, and gives the command a small environment that has the
  toolkits take Wayland. `--menu` offers the folder's programs in the launcher, and `--end` takes the mounts away.
- The launcher reads `~/.local/share/applications` beside `/usr/share/applications`, and again when either has changed. A
  file of one's own stands for the machine's of the same name.
- ´, `, ^ and ¨ wait for the letter that they go on, in CosmoOS's programs too.
- A switch in Settings starts the desktop with a login at the console.

[The guide](../guide/desktop.md) has a page for all of it.

## How it is done

`linux-run` is a shell script of the desktop's package; BusyBox gains its `chroot`. It is no container: what runs there
is root and sees the machine's devices and processes. What a program's file has in its `Exec` for a shell to read is given
to one in the folder, not to the one that the launcher starts programs with. `/etc/profile` starts the desktop where the terminal is
`/dev/console` and `desktop.conf` says `start=yes`, before the welcome, and the shell goes on after it.

## Tests

- `make test-desktop` on x86-64 and AArch64: `lxwin`, a freestanding Linux program that speaks Wayland by itself, is
  put into a folder, offered by `linux-run --menu`, started from the launcher, and seen; the Terminal pastes what it
  copied. A login shell on the console starts the desktop once that is chosen, and goes on when it is left.
- `make test-desktop-host`: two of these with each other; what `--menu` writes, and forgets; a program that is installed
  while the desktop runs; the switch in Settings; each accent of both layouts.
- By hand, on x86-64 with Ubuntu 24.04: `mousepad` (GTK 3), `gtk4-widget-factory`, `featherpad` (Qt 5) and `foot`
  open and take typing. In a folder made of Ubuntu's required packages, `dpkg` configures all of them, and
  `apt-get update` and `apt-get install mousepad` work.

What was missing in the Linux personality for these is fixed apart: larger shared memory (`memory-files`),
`FUTEX_WAKE_OP` for Qt (`futex-wake-op`), and `mremap` that moves, for `apt` (`mremap-move`).

## Limits

- Programs that speak X11 only do not open. No input method for Chinese, Japanese or Korean; no scale for sharp screens.
- A distribution's programs were not tried on AArch64, only `lxwin`.
- Ubuntu's own base archive was not what was tried: the folder was made from the same packages.
- A browser was not tried.
