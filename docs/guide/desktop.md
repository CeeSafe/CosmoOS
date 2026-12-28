# The desktop

A desktop with windows, a menu bar and a dock, as a package of the release after v1.1.3: no image has it. It
draws with the processor, so it needs no graphics driver, only a screen: the one that the firmware left, or
a virtual machine's.

```text
cosmo$ pkg install desktop
cosmo$ cosmo-desktop
```

It is the console's, and root's: only root may have the screen, the keyboard and the pointer. **Leave the
desktop**, in the menu at the top left, brings the console back.

## What is there

- **Files**: folders, copies and moves, a search, and a trash. Two presses open a file with the program that
  says it opens its kind.
- **Terminal**: the shell, in as many windows as you like. Ctrl+Shift+C and Ctrl+Shift+V copy and paste.
- **Settings**: light or dark, the dock's size, the keyboard's layout, the pointer, and what the machine is.

| Keys | |
|---|---|
| Super+Space | the launcher: type a name, then Enter |
| Super+Tab | the next window |
| Super+W | closes the window |
| Super+Q | closes all windows of its program |
| Super+H | puts it away; its picture in the dock brings it back |
| Super+M | makes it as large as the screen has room for, and back |
| Super+F | gives it the whole screen, and back |
| Super+Shift+Q | leaves the desktop |

Super is the key with the system's sign, Command on a Mac's keyboard.

To have it with each login at the console, turn on "The desktop starts with a login at the console" in
Settings, under About CosmoOS. Logins by ssh stay as they are.

## Linux programs

Programs made for Linux with windows open beside CosmoOS's own, and copy and paste with them, where they speak
Wayland: those made with GTK 3 or 4 or with Qt do. Programs for X11 alone do not. They need the libraries of
their distribution, so they come from one, in a folder of its own. Ubuntu publishes such a folder as "Ubuntu
Base", a `.tar.gz` for each release and architecture:

```text
cosmo$ mkdir -p /srv/ubuntu
cosmo$ tar xzf ubuntu-base-24.04-base-amd64.tar.gz -C /srv/ubuntu
cosmo$ linux-run /srv/ubuntu apt-get update
cosmo$ linux-run /srv/ubuntu apt-get install -y mousepad
cosmo$ linux-run --menu /srv/ubuntu
2 programs of /srv/ubuntu are in the launcher.
```

`linux-run FOLDER COMMAND` runs a command of that system, and `linux-run FOLDER` its shell. `linux-run --menu`
offers its programs in the launcher; run it again when you have installed another.

What runs there is root, and has the machine's devices, `/proc`, `/sys` and `/tmp`: the folder keeps its files
apart from CosmoOS's and is no wall against a program that you do not trust. Its other folders are its own, so
a document for it goes under `/srv/ubuntu/root`. Before you remove the folder, take away what `linux-run`
mounted in it:

```text
cosmo$ linux-run --end /srv/ubuntu
cosmo$ rm -r /srv/ubuntu
```

Sound from these programs, their pictures in the dock, and programs that draw with a graphics chip are not
there yet ([limitations](limitations.md)).
