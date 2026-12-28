# Desktop: design

## One loop

`cosmo-desktop` is one process with one thread. It waits (`poll`) for a client, the keyboard and
pointer, or the next thing that is due by the clock; does all that came; and draws once, at most
every 16 ms. With nothing new it draws nothing and sleeps, a second at the longest.

Nothing in the loop waits for a client. Each connection's bytes are read as far as they are there,
and written as far as there is room; what is left waits in the link, up to 4 MiB, over which the
client is let go. A client's requests are done for 8 ms, then the next one's: what is left of them
waits for the next turn, which comes at once. What is copied goes from one program to another through a pipe of theirs, which
the desktop only passes on.

## The picture

A client draws into shared memory and says which part is new. The desktop copies that part when the
client commits and gives the buffer back at once, so a client may do with its file what it likes: a
file that grows shorter costs the client its picture, not the desktop its life (it is read with
`pread`, never mapped).

There are two pictures in memory. `scene` is the wallpaper and the windows with their shadows and
round corners. `frame` is what the screen shows: the scene, under the glass of the menu bar and the
dock, the shell's sheet and the pointer. Each change is a rectangle in `damage`; only those are put
together again and written to the screen, a rectangle to a write. So the pointer costs its two
places and no window, and a line typed in the Terminal costs that line.

The menu bar, the dock, the menus and the launcher are one CeeUI view, `shell.cee`, drawn over
nothing, with an alpha, when something in it changed. Where glass is, the scene under it is made a
quarter as large, blurred, and kept until something under it changes. A title bar is drawn once for
each title, width and state, on a small board of its own.

There is no GPU here, and none is asked for: `CeeUI`'s renderer is a program like any other.

## The shell only asks

The views show what `ShellState` says and send an `Ask`; `main.cee` does it. The keys with Super do
the same, so there is one way to close a window, whoever asks.

Leaving, a restart and shutting down first ask every window to close, as a program may have
something to keep, and are done when the last has gone. Asked for a second time, they are done at
once. A window that stays for thirty seconds ends the leaving and not the window.

## Clients and their things

A client names its objects by numbers. Each client has a table from its numbers to handles, and what
a handle names lives in a keyed collection (`SlotMap`) that finds nothing once the thing is gone. So
no number a client sends can reach another client's things, and nothing dangles when a program ends
in the middle.

A request is checked before it does anything: its object, its number, its arguments' lengths, and
then what the protocol says of their values. What is wrong ends that connection with the protocol's
error and touches no other.

## The keyboard

A key has two names: the USB usage that `/dev/input` says, and the number of Linux's input layer
that Wayland's clients expect. `keys.cee` has one table for each layout, US, UK, German and French,
and writes it out in XKB's language for clients. CosmoOS's own programs read that same text back, so
a layout that is wrong is wrong for everyone and is seen. An accent's key (^ and ´ on a German keyboard, ^ and ¨ on
a French one) types nothing until the letter that it goes on: XKB's `dead_` names say so to a Linux program, which
puts the two together itself, and `Accents` does it for CosmoOS's own.

## What was chosen

`~/.config/cosmo/desktop.conf` is a file of `name=value` lines. Settings writes it whole, in the
place of the old one, and the desktop and its programs look once a second whether it is another one.
There is no other channel between them: an editor does as well. A value that is not one is the usual
one.

## The programs

`desktop/window` is a Wayland client that knows nothing of CosmoOS's desktop: it asks for a title bar
drawn by the server, and does without where there is none. Presses and keys that come together reach
CeeUI in frames of their own and in their order, since a frame takes one of each.

The Terminal is a terminal of its own (`term.cee`): what `TERM=xterm-256color` promises, 5000 lines
kept, and long lines broken anew when the window changes its width. A program that writes without end
is read between frames, for a bounded time, so the window goes on hearing the person. One that asks
the terminal without end, and does not read, has 4 KiB of answers kept for it. The window goes with
its shell, also when something that the shell started still has the terminal.

A program that asks for the mouse hears of its three buttons, its wheel notch by notch, and its moves,
as xterm tells them; with Shift held the pointer chooses text all the same. An accent of its own is
drawn together with its letter, by the font's own rules; characters that only join or part others
are left out.

Files does its work on folders in `folder.cee`, which draws nothing and is tested alone. A copy is made
beside its place under the hidden name `.copying`, open to nobody else, and takes its name when it is
whole; one that was ended by force leaves that. A move across disks copies, first asking whether it may
remove, and then removes what it copied, but not what was made or changed meanwhile: that stays, and
Files says so. It keeps owners where the system lets it, and holes; two names of one file become two.
Deleting moves to `~/.local/share/Trash`, in the form that other desktops use, and only the trash
deletes for good, after a question. What was on a disk that is gone is not put back into the folder
where that disk was. A window that is closed while it works asks whether to stop.

A file is opened by the program whose `.desktop` file names its kind, else it is started when it is a
program (it may be run, and begins as one: some disks call every file a program), else text goes to
the Terminal. The shell gets the file as `"$1"`. A `.desktop` file that names it in a quoted word is
passed over, since a second shell might read the name there.

The file of choices is the person's too: Settings writes the lines it knows and leaves the others.

## The start

`cosmo-desktop` on the console, or with the login: a switch in Settings writes `start=yes`, and
`/etc/profile` then starts it before the welcome. It asks for the console's own terminal, so neither an
SSH session nor a shell in the desktop's Terminal starts another. When it is left, or can't start because
there is no screen, the login's shell is there.

## Not there

- Three dimensions, video and a GPU's buffers; more than one screen; a scale for sharp screens.
- X11 programs; dragging from one window to another; input methods for Chinese, Japanese and Korean.
- A login of its own: the console's is asked first. It is root's, since only root has the screen and the input.
- The firmware's framebuffer is written uncached on x86-64, so without a display driver large changes
  are slow.
