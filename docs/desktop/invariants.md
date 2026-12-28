# Desktop: invariants

**D1. Nothing a client sends can end the desktop or change another client's things.** Every length is
checked in `link.cee`, every object looked up in the client's own table, and a wrong request ends
that connection only. Check: `desktop_test.py`, `faults`, `gone` and `noise` (requests at random, in
the protocol's form and out of it). Gap: the noise is some thousand messages, not a fuzzer's hours.

**D2. The desktop maps no client's memory.** Pixels and texts are read with `pread` from the file as it
is, so one that is shorter than was said reads as nothing. Check: `short`.

**D3. One client's pictures take no more than 32 screens full of the desktop's memory**, and no more than
65,536 objects. A client that asks for more is let go with `no_memory`. Check: `faults`, "more memory
than there is", and that the same memory can be used again and again. Gap: many clients together can
still take more than the machine has; they are the person's own programs.

**D4. The desktop never waits for a client.** Every socket is non-blocking, and what a client does not
read is bounded at 4 MiB. Check: review of `Link.flush`; `resize`, with a client that is behind.

**D5. What is drawn a piece at a time is what a picture drawn whole would be.** Check: `whole` does things
at random and compares each picture, dot by dot, with the one after `redraw`.

**D6. Only the front window hears the keys, and only the window under the pointer the pointer**, but for a
pull that began in a window, which it hears to the end. Check: `focus`, `pointer`, `popup`.

**D7. The socket is its owner's alone** (mode 0600, set before the first connection can be made): who is
connected may paste what was copied. Check: `bars` reads the mode; `unix_connect`
asks for the right to write (`kernel/ipc/unix.c`).

**D8. The console comes back.** The screen and the input are given up when the process ends, however it
ends, by the kernel's own rule for the two devices. Check: `make test-desktop`, step f; `make
test-display`, check h.

**D9. Files never writes over a file, and removes one for good only from the trash and after a question.** A
new name that is taken is refused, a copy takes a free one. Check: `folder_tests.cee`; `files_test.py`,
`rename`, `copy`, `trash`. A name is taken by a rename that does not replace, so another program cannot
come in between; where a system has none (CosmoOS and Linux have), Files looks first, and then it can.
