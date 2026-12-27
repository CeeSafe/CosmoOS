# Overlays

2026-12-24, branch `overlay-mounts`. Backlog VFS-5 narrowed.
The first unit of the fourth step to running ordinary containers: images.

## Before and after

Before: `mount -t overlay` was `ENODEV`. The image of a container is a stack of layers, and
every container would have needed a whole copy of it.

After: the layers are shown as one tree. A program writes in it, and the layers stay as they
are, so any number of containers share one image. Only what a container changes takes room.

## How it is done

[Design](../kernel-services/vfs/design.md), "Overlays". In short:

- A file is a vnode that stands for a layer's own, as a bind's does, so nothing is cached
  twice and a program from an image is in memory once for all its containers.
- What is about to change is copied into the topmost layer first, by way of a work directory
  and a rename, so half a file is never seen.
- A name that is gone leaves a whiteout. A directory made anew over a lower one is opaque, a
  mark that ramfs and cosmofs keep with the directory. The format's version stays: the word
  was 0 in every inode, and older kernels carry it along.
- The caller's rights are asked of what the overlay shows. The work in the layers is done
  with the kernel's, which a thread has only while it is inside `overlay.cee`.

## Found by its test

`test_overlay` fails each allocation of a call in turn. Before it did, two faults got by:

- **A rename over a full directory** (in the VFS, since its first day; backlog VFS-21): when
  the look at the new name failed for want of memory, the rename went on as if nothing were
  there. The overlay moved the full directory away and lost what was in it.
- **A copy was left in the work directory** when a directory on its way could not be copied.
  The next mount's copies have the same names, so each of them would have failed. The copy
  goes now, and a mount clears away what a crash left.

## An independent reading

A second reading of the unit, by itself and against Linux, found thirteen points. Each is changed and has a test, but
where it says otherwise:

1. A program could not be run from an overlay's lower layer: `exec` asked the overlay's vnode for its text.
2. A bind of one file of an overlay stood for the layer's, so a write through it changed the lower layer.
3. A file that was taken away or replaced while another thread waited to copy it was copied back under its old name.
   (No test sets the two threads against each other; the state that the second finds has one.)
4. A new file, link or directory where a whiteout was: the whiteout went first, so when the rest failed the lower
   layer's file showed again.
5. A rename whose last step, the whiteout for the old name, failed left both names; what the step said was ignored.
6. A layer's error other than "not there" was taken as "not there": in the search for what lies below, in a listing,
   in a new name.
7. A file open to be read went on reading the lower one after a copy, unlike Linux since 4.19, and its locks were
   others than those of who opened the copy.
8. A listing left out a name that was copied up while it was read.
9. inotify was told of a layer's file, not of the overlay's that the program watches.
10. The work directory could be the topmost layer, in it or around it; two overlays with one gave their copies the same
    names, and the second's mount swept the first's away.
11. Opening a lower layer's pipe for writing copied it.
12. A file that could not be entered for want of memory was made all the same, and the call answered `ENOMEM`.
13. A backslash in `upperdir` and `workdir`, before a colon or a comma, was taken as part of the name.

The tests for them found two more, which are in `main`:

- **`mkdir` where the look at the name fails** (backlog VFS-21, which has the rename's): the directory was made as if
  nothing were there, so a disk that could not be read got a second entry of the same name. The three other calls that
  make a name have it right.
- **`inotify_add_watch` with a relative path** (backlog LX-49) looked it up from the root, not from the working
  directory, so a watch of `.` was one of `/`.

## GitHub's reviewer

It found four more on the pull request. Each is changed, and `overlay_reviewed` fails without each change:

1. A listing from a place below the first layer's, which a program may seek to, stopped the kernel by an underflow.
2. A file with two names was taken for gone when one of them went, so the next to open it by the other had another
   vnode, and did not see its locks. A lower layer's file kept the name that it was copied up under after `link` gave it
   a second, with the same effect.
3. `chown` with neither an owner nor a group is anybody's, and changed the lower layer's file in place. It is copied up
   now. That call also took the set-id bits off a file that is not the caller's, which `main` has too (backlog VFS-22).
4. Files of two layers can have one inode number, and `inotify` took them for one file.

## Validation

- Whole boots with four CPUs under QEMU: x86-64 240.9 s, ARM64 312.1 s, beside CI: on that slower host the time limits of the self-tests and of the boot were doubled. What decides is CI, with the limits in the tree, which this does not change.
- `test-busybox` on release images of both architectures, and the installed system's network and login test without its step on the internet.
- The analyser has nothing new to say on either architecture.

## Gaps

- An overlay cannot be a layer of another. Container tools do not ask for that by default.
- Directories that a lower layer has a part of cannot be renamed (`EXDEV`), as on Linux
  without `redirect_dir`. `mv` copies then.
- A mapping of a file made before it was copied up goes on showing the lower one, as on Linux.
- A crash between the two renames that put a directory in a whiteout's place, or a whiteout in a directory's, leaves the
  name as the lower layer has it. Linux swaps the two in one step (`RENAME_EXCHANGE`), which no file system here has.
- A Linux program sees a whiteout in a layer as the symbolic link that it is, and cannot read
  or set the opaque mark yet: a later unit of this step, where container storage needs it.
