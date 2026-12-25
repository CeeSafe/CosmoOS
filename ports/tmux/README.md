# ports/tmux

tmux, the `tmux` package: a session on the server that outlives the ssh
connection it was started from. `pkg install tmux`, then `tmux new -s work`;
`^B d` leaves it, `tmux attach -t work` finds it again.

| Source | Version | SHA-256 |
|---|---|---|
| tmux | 3.8a (`tmux-3.8a.tar.gz`, the project's GitHub release) | `fabf29af2d69e2760f3d07aed912f281907290a25ec4459e31e4b8cff154d0c9` |

`scripts/fetch-pinned.py` fetches it as it does the others
(`ports/busybox/README.md`). The digest was taken from the file as fetched
on 2026-12-23.

## The build (`tmux.mk`)

`configure` through BusyBox's `cc` wrapper (a static link), with libevent
(`ports/libevent/`) and ncurses (`ports/ncurses/`) given by their flags.
Inside a session `TERM` is `tmux-256color`, which ncurses knows here since
this port: a full-screen program linked with it, like nano, works in a pane.

## The package (`package`)

`/usr/bin/tmux`, mode 0755. A package's version is dotted numbers, so 3.8a
is `3.8.1`. The terminal you connect from must be one of the four ncurses
knows: `xterm-256color`, `tmux-256color`, `vt100` or `linux`. `/etc/tmux.conf` and
`~/.tmux.conf` are read if you make them.
