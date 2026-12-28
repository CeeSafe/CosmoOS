# Desktop: invariants

**D1. Nothing a client sends can end the desktop or change another client's things.** Every length is
checked in `link.cee`, every object looked up in the client's own table, and a wrong request ends
that connection only. A new object's number is checked before anything is made for it, and no number that a
client gives is added to another before both are known to be small. Check: `desktop_test.py`, `faults`,
`popups`, `gone` and `noise` (requests at random, in the protocol's form and out of it). Gap: the noise is some thousand messages, not a fuzzer's hours.

**D2. The desktop maps no client's memory.** Pixels and texts are read with `pread` from the file as it
is, so one that is shorter than was said reads as nothing. Check: `short`.

**D3. One client has so much of the desktop's memory, files and time, and no more**: 32 screens full of
pictures, 65,536 objects, and of those 4,096 surfaces, 4,096 regions, 256 windows, 256 files and 256
sources of what is copied. One that asks for more is let go with `no_memory`; there are 128 clients at
most. Its requests are done for 8 ms before the others have their turn, and of the surfaces of one
window only those are drawn that fit into 32 screens full, one over the other. Without a file for
another client the desktop tries again after a second. Check: `faults`, `share`, `accept`, `turns`.
Gap: many clients together can still take more than the machine has; they are the person's own
programs. One request copies up to 32 screens full in one piece.

**D4. The desktop never waits for a client.** Every socket is non-blocking, and what a client does not
read is bounded at 4 MiB and 256 files, as it is written and not only when it is sent. Over that the
client is let go. Check: `share`; `resize`, with a client that is behind.

**D5. What is drawn a piece at a time is what a picture drawn whole would be.** Check: `whole` does things
at random and compares each picture, dot by dot, with the one after `redraw`.

**D6. Only the front window hears the keys, and only the window under the pointer the pointer**, but for a
pull that began in a window, which it hears to the end. A menu gets the keys only when its program has
them, and gives them up when another program comes in front; only the program whose surface is pressed
can have its window moved; only the one that has the keys says what is copied. The desktop's own
shortcuts are heard by nobody, also not by the window that one of them brings. Check: `focus`,
`pointer`, `popup`, `apart`.

**D7. The socket is its owner's alone** (mode 0600, set before the first connection can be made): who is
connected may paste what was copied. Check: `bars` reads the mode; `unix_connect`
asks for the right to write (`kernel/ipc/unix.c`).

**D8. The console comes back.** The screen and the input are given up when the process ends, however it
ends, by the kernel's own rule for the two devices. Check: `make test-desktop`, step f; `make
test-display`, check h.

**D9. Files never writes over a file, and removes one for good only from the trash and after a question.** A
new name that is taken is refused, a copy takes a free one, and a copy that fails takes away only what it
made itself. What is asked about is what is deleted, whatever is chosen while the question waits. In the
trash is what lies there by the real folders on its way: a link in it leads nowhere from which anything
can be deleted. Check: `folder_tests.cee`; `files_test.py`, `rename`, `copy`, `trash`, `question`, `which`, `into_trash`, `close`. A name is taken by a rename that does not replace, so another program cannot
come in between; where a system has none (CosmoOS and Linux have), Files looks first, and then it can.
