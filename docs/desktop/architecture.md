# Desktop: architecture

The desktop is programs and nothing in the kernel. `cosmo-desktop` has the screen
(`/dev/display`), the keyboard and the pointer (`/dev/input`;
[diagnostics](../kernel/diagnostics/design.md), "A program's screen"), draws the menu bar, the
dock and the windows with the processor alone, and is the server that programs with windows
speak to. Its own programs, Terminal, Files and Settings, are ordinary clients.

```
 cosmo-terminal   cosmo-files   cosmo-settings   any Wayland client
        \              |              |              /
         \   a UNIX socket each: wayland-0 in XDG_RUNTIME_DIR
          \            |              |            /
                 cosmo-desktop (one process, one thread)
                 |                         |
           /dev/display               /dev/input
```

What the windows speak is **Wayland**, the protocol of Linux's desktops: that is what lets a
Linux program open a window here, once its libraries are there (DRV-16). Nothing of another
implementation is used: the wire, the server and the client are CosmoOS's own, in CeeSafe.

What is drawn is drawn with **CeeUI** (https://github.com/CeeSafe/CeeUI), a library of views
in CeeSafe with a renderer of its own, at the owner's wish. It is a pinned source
(`ports/desktop/desktop.mk`), as the typefaces are: Inter and JetBrains Mono.

## The packages (`desktop/`)

Each is a CeeSafe package with a `ceesafe.toml`, built by the compiler that builds the kernel
(`scripts/cee-gen.py`), but hosted: static programs on musl, as the ports are.

| Package | What it is | Needs |
|---|---|---|
| `wire` | A Wayland connection's bytes and files, for either end; shared memory; a pseudo-terminal | nothing |
| `keyboard` | The keyboard: key numbers and layouts | nothing |
| `look` | A picture that CeeUI draws (`Board`), and the colours and choices of the desktop | CeeUI |
| `session` | `cosmo-desktop` | `wire`, `keyboard`, `look` |
| `window` | A window, for a program that CeeUI draws | `wire`, `keyboard`, `look` |
| `terminal`, `files`, `settings` | `cosmo-terminal`, `cosmo-files`, `cosmo-settings` | `window` |

They are an installed package, `desktop` (`ports/desktop/`), and in no boot image.

## Inside `cosmo-desktop`

| File | Owns |
|---|---|
| `screen.cee` | the two devices, or a test's stand-ins for them |
| `model.cee`, `protocol.cee` | what clients made, and their requests one by one |
| `desk.cee` | the windows' order and places, the pointer, who has the keys, what changed |
| `paint.cee` | the picture: wallpaper, windows, shadows, glass, the pointer |
| `shell.cee`, `sheet.cee` | the menu bar, the dock, the menus, the launcher and the title bars, as CeeUI's views |
| `apps.cee` | the programs that are offered: `/usr/share/applications/*.desktop` |
| `main.cee` | the loop |
