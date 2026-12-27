# A seek in /dev/null

2026-12-26, branch `null-seek`. Backlog LX-48.

Before: `lseek` was refused (`-ESPIPE`) for every device file. `ssh` with
`UserKnownHostsFile=/dev/null`, which scripts use, adds to that file and looks at its end
first: "Failed to add terminating newline to /dev/null: Invalid seek", at each connection.

After: for `/dev/null`, `/dev/zero`, `/dev/full`, `/dev/random` and `/dev/urandom` it
answers 0, wherever the seek goes, as on Linux; from an origin that does not exist it is `-EINVAL`. A device says so in its operations
(`chrdev_ops.rewinds`). Terminals, pipes and sockets refuse as before.

Found in the log of `make test-ports`, which passed all the same.

## Validation

`lxdev`, part `devices`: three seeks in each of the five, and one in a pipe; the same
program passes on Linux. `test_vfs` seeks in a device that is always at its start, in one that is
not, and in a node without a device; `tools/null-seek-probe.py` passes, and with `--old`, where
every device refuses, that check fails.
- Whole boots with four CPUs under QEMU: x86-64 257.0 s, ARM64 339.0 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `lxdev` seeks in each of the five devices, on both architectures and on Linux.
- The analyser has nothing new to say on either architecture.
