# Desktop: API

## Starting and leaving

`cosmo-desktop`, on the machine's console as root: `/dev/display` and `/dev/input` are root's.
It ends with "Leave the desktop" in the first menu or Super+Shift+Q, and the console's text is
back. Exit status 0; 1 when it cannot have the screen, its fonts or its socket.

| Variable | What it is | Without it |
|---|---|---|
| `XDG_RUNTIME_DIR` | where the socket `wayland-0` is made | `/tmp` |
| `COSMO_DESKTOP_FONTS` | the directory of `Inter.ttf` and `JetBrainsMono.ttf` | `/usr/share/fonts/cosmo` |
| `COSMO_DESKTOP_APPLICATIONS` | the `.desktop` files | `/usr/share/applications` |
| `COSMO_DESKTOP_CHOICES` | the file of what was chosen | `desktop.conf` in `$XDG_CONFIG_HOME/cosmo`, or `~/.config/cosmo` |
| `COSMO_DESKTOP_SCREEN`, `COSMO_DESKTOP_CONTROL` | a screen in memory, and a socket for a test's hands (`screen.cee`) | the devices |

The programs that it starts have `WAYLAND_DISPLAY` and `XDG_RUNTIME_DIR` set.

## Keys

| Keys | What they do |
|---|---|
| Super+Space | the launcher: a program by its name |
| Super+Tab | the next window |
| Super+W, Super+Q | closes the window; closes every window of its program |
| Super+H, Super+M, Super+F | hides it; zooms it; fills the screen |
| Super+Shift+Q | leaves the desktop |

Every other key is the front window's.

## The protocol

| Interface | Version | Not there |
|---|---|---|
| `wl_compositor`, `wl_subcompositor` | 5, 1 | a synchronised subsurface shows its commits at once |
| `wl_shm` | 1 | formats other than ARGB8888 and XRGB8888 |
| `wl_output`, `wl_seat` | 4, 7 | touch |
| `xdg_wm_base` | 5 | the window menu |
| `zxdg_decoration_manager_v1` | 1 | the desktop draws the title bar for a client that asks for it |
| `wl_data_device_manager` | 3 | what a program copies while it does not have the keys; dragging from one window to another; copy and paste are there |
| `wp_viewporter`, `wp_cursor_shape_manager_v1` | 1, 1 | a part of a buffer in less than whole dots: they are rounded outwards |

There is no GPU, so no buffer but one of shared memory. X11 programs need an X server that is
itself a Wayland client; there is none yet.

## A program in the dock

A `.desktop` file, as on other desktops: `Name`, `Exec`, `NoDisplay`, `MimeType`, and three keys
of CosmoOS's: `X-Cosmo-Symbol` (a picture's name in CeeUI), `X-Cosmo-Colors` (two of them, for the
ground) and `X-Cosmo-Dock=true` (the dock always has it). A window is its program's when its
`app_id` is the file's name without the ending.

A program that no such file speaks of, a Linux program in a container for one, is in the dock while it has a window, with
the first letter of its name: what follows the last dot of its `app_id`.

## A program of CosmoOS's own

`desktop/window`: `Window.open`, then `wait`, a frame of CeeUI, and `show` in a loop.
`desktop/files/src/main.cee` is an example. The interface is this tree's own and may change.
