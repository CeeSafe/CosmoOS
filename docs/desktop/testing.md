# Desktop: testing

## On the build computer: `make test-desktop-host`

The desktop's programs are built for this computer and draw into memory: `COSMO_DESKTOP_SCREEN` gives a
size, and `COSMO_DESKTOP_CONTROL` a socket on which the test moves the pointer, presses keys and takes
pictures (`desktop/session/src/screen.cee`). `tests/desktop/all.py` runs all of it.

| Test | What it drives |
|---|---|
| `ceesafec test` in `keyboard` and `files` | the keyboard's tables, to XKB's text and back; folders, copies and the trash |
| `desktop_test.py` | the desktop, what a program may and may not do to it, with `wl.py`, a Wayland client in Python that shares no code with it |
| `terminal_test.py` | the Terminal: the screen that a program's bytes leave, the bytes that keys send |
| `linux_test.py` | `tests/linux/lxwin.c`, a Linux program with a window that knows Wayland's bytes and no library, on a computer that is Linux; what `linux-run` puts into the launcher |
| `files_test.py` | Files in a home of its own; `COSMO_DESKTOP_MOUNTS` keeps this computer's disks out of its window |
| `settings_test.py` | Settings: what is kept in the file, and that the desktop follows it |

Each file is a list of checks that run by themselves too: `desktop_test.py DESKTOP FONTS focus`.

## In CosmoOS: `make test-desktop`

`tests/boot/desktop_test.py` boots the live image with a virtio-gpu screen, a tablet and a keyboard, and
installs the package from a repository that it serves. It then works the desktop by what QEMU's screen
shows: a press on the dock opens the Terminal, a command typed there runs, Settings keeps what is chosen,
Files opens, Super+W closes, a Linux program (`lxwin`) opens from a folder and gives the Terminal what it
copied, leaving brings the console's text back, and a login shell starts the desktop where that is chosen. It reports the time to the first
picture and each program's memory.

It found, on its first run, that closing a window with a key held down ended the desktop; the host test
has that since (`focus`).

## Not tested

A real display and a real mouse; a screen larger than 1920x1080 in CosmoOS; hours of use.
