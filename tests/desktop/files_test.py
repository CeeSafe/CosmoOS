#!/usr/bin/env python3
"""Files, on this computer: a window of the desktop, with folders of the test's own behind it.

    files_test.py FILES DESKTOP FONTS [CHECK...]

FILES and DESKTOP are cosmo-files and cosmo-desktop built for this computer. What Files does with files without its
window is tested beside it (desktop/files/tests). Here the test types and points, and looks at the disk.
"""
import os
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from desktop_test import GREEN, RIGHT, checks_of, run, same  # noqa: E402
from wl import Window  # noqa: E402

FILES = ""
CONTROL, SHIFT, ENTER, ESCAPE, F2, DELETE, HOME, END, BACKSPACE = 29, 42, 28, 1, 60, 111, 102, 107, 14
A, C, F, H, N, V, W, X, COMMAND = 30, 46, 33, 35, 49, 47, 17, 45, 125


def wait(what, name, seconds=8):
    end = time.time() + seconds
    while time.time() < end:
        if (got := what()):
            return got
        time.sleep(0.02)
    raise AssertionError(f"{name}: not after {seconds} seconds")


def files(d, *names, **more):
    """Files on a folder with these: a name with a slash at its end is a folder."""
    home = d.dir / "home"
    home.mkdir()
    for name in names:
        if name.endswith("/"):
            (home / name).mkdir()
        else:
            (home / name).write_text(name)
    d.start(FILES, HOME=str(home), **more)
    d.window = 0
    wait(lambda: drawn(d), "the window")
    return home


def drawn(d):
    """Whether the window is there, with its column in it."""
    s = d.shot()
    return s.at(500, 300) == (255, 255, 255) and s.at(100, 500) == (0xee, 0xf3, 0xf6)


def settle(d):
    """Until two pictures are the same: what was asked for has been drawn."""
    last = None
    for _ in range(100):
        now = d.shot().dots
        if now == last:
            return
        last = now
        time.sleep(0.06)
    raise AssertionError("the picture does not come to rest")


def cell(k):
    """A file's picture, by its place: the window is 860 by 540 on a desktop of 1000 by 700, at 70, 71."""
    return 70 + 178 + 12 + 54 + k % 6 * 108, 71 + 38 + 46 + 8 + 28 + k // 6 * 94


def names(home):
    return sorted(p.name for p in home.iterdir() if not p.name.startswith("."))


def check_open(d):
    """Two presses open a folder, Backspace goes up again, and Enter opens the one that was left."""
    home = files(d, "one/", "one/inside.txt", "two.txt")
    d.press(*cell(0))
    d.press(*cell(0))
    settle(d)
    d.key(HOME)
    d.key(F2)
    d.type("x\n")
    wait(lambda: names(home / "one") == ["x"], "a new name in the folder")
    d.key(BACKSPACE)
    settle(d)
    d.key(ENTER)
    settle(d)
    d.key(CONTROL, N)
    settle(d)
    d.key(ENTER)
    wait(lambda: names(home / "one") == ["New folder", "x"], "a folder made in it")


def check_rename(d):
    """F2 gives a file another name, Escape leaves it, and a name that is taken is refused."""
    home = files(d, "one.txt", "two.txt")
    d.press(*cell(0))
    d.key(F2)
    d.type("three.md\n")
    wait(lambda: names(home) == ["three.md", "two.txt"], "the name")
    d.key(F2)
    d.type("four")
    d.key(ESCAPE)
    settle(d)
    d.key(F2)
    d.type("two.txt\n")
    settle(d)
    d.key(F2)
    d.type("a/b\n")
    settle(d)
    same(names(home), ["three.md", "two.txt"], "after names that can't be")
    same((home / "three.md").read_text(), "one.txt", "what is in it")


def check_copy(d):
    """Copy, cut and paste: a copy beside its file has another name, and what is cut moves."""
    home = files(d, "to/", "a.txt", "b.txt")
    d.press(*cell(1))
    d.key(CONTROL, C)
    d.key(CONTROL, V)
    wait(lambda: names(home) == ["a 2.txt", "a.txt", "b.txt", "to"], "the copy")
    settle(d)
    d.press(*cell(0))
    d.key(SHIFT, END)
    d.do(f"move {cell(0)[0]} {cell(0)[1]}")
    d.do(f"key {CONTROL} 1")
    d.press(*cell(0))  # all but the folder
    d.do(f"key {CONTROL} 0")
    d.key(CONTROL, X)
    d.press(*cell(0))
    d.press(*cell(0))
    settle(d)
    d.key(CONTROL, V)
    wait(lambda: names(home) == ["to"] and names(home / "to") == ["a 2.txt", "a.txt", "b.txt"], "what was moved")
    settle(d)
    d.key(BACKSPACE)
    settle(d)
    d.press(*cell(0))
    d.key(CONTROL, C)
    d.press(*cell(0))
    settle(d)
    d.key(CONTROL, V)
    settle(d)
    same(names(home / "to"), ["a 2.txt", "a.txt", "b.txt"], "a folder pasted into itself")


def check_trash(d):
    """Delete moves to the trash; there a file can be put back, and is deleted for good only after a question."""
    home = files(d, "a.txt", "b.txt", "c.txt")
    trash = home / ".local/share/Trash"
    d.press(*cell(0))
    d.key(SHIFT, 106)
    d.key(DELETE)
    wait(lambda: names(home) == ["c.txt"] and names(trash / "files") == ["a.txt", "b.txt"], "the trash")
    settle(d)
    d.press(150, 201)  # its place in the column
    settle(d)
    x, y = cell(0)
    d.press(x, y, RIGHT)
    settle(d)
    d.press(x + 60, y + 18)
    wait(lambda: names(home) == ["a.txt", "c.txt"], "what was put back")
    settle(d)
    d.press(*cell(0))
    d.key(DELETE)
    settle(d)
    same(names(trash / "files"), ["b.txt"], "before the answer")
    d.press(616, 325)
    wait(lambda: names(trash / "files") == [] and names(trash / "info") == [], "deleted")
    same(names(home), ["a.txt", "c.txt"], "the others")


def trashed(home, *names):
    """Files in the trash, thrown away from home."""
    trash = home / ".local/share/Trash"
    for name in names:
        (trash / "info").mkdir(parents=True, exist_ok=True)
        (trash / "files" / name).parent.mkdir(parents=True, exist_ok=True)
        (trash / "files" / name).write_text(name)
        (trash / "info" / f"{name.split('/')[0]}.trashinfo").write_text(f"[Trash Info]\nPath={home}/{name.split('/')[0]}\n")
    return trash


def in_trash(trash):
    return sorted(p.name for p in (trash / "files").iterdir())


def check_question(d):
    """What is asked about is what is deleted, whatever is pressed meanwhile; and the trash is emptied of hidden files too."""
    home = files(d, "outside/", "outside/keep.txt")
    trash = trashed(home, "a.txt", "b.txt", ".hidden")
    (trash / "files" / "z").symlink_to(home / "outside")
    d.press(150, 201)
    settle(d)
    d.press(*cell(1))  # a.txt: the link to a folder is before it
    d.key(DELETE)
    settle(d)
    for keys in ((106,), (END,), (CONTROL, A), (ENTER,), (BACKSPACE,), (F2,), (CONTROL, X)):
        d.key(*keys)
    settle(d)
    same(in_trash(trash), [".hidden", "a.txt", "b.txt", "z"], "before the answer")
    d.press(616, 325)
    wait(lambda: in_trash(trash) == [".hidden", "b.txt", "z"], "the one that was asked about")
    settle(d)
    # The link is not a way out of the trash, from where files outside it could be deleted.
    d.press(*cell(0))
    d.press(*cell(0))
    settle(d)
    d.key(CONTROL, A)
    d.key(DELETE)
    settle(d)
    d.key(ESCAPE)
    settle(d)
    d.press(700, 500, RIGHT)
    settle(d)
    d.press(730, 518)
    settle(d)
    d.press(616, 325)
    wait(lambda: in_trash(trash) == [], "an empty trash")
    same(list((trash / "info").iterdir()), [], "its notes")
    same(names(home / "outside"), ["keep.txt"], "what the link named")


def check_start(d):
    """Started on a folder that is named from where the program is, it throws away and puts back as from anywhere."""
    home = d.dir / "home"
    (home / "sub").mkdir(parents=True)
    (home / "sub" / "a.txt").write_text("a")
    d.start("sh", "-c", 'cd "$HOME/sub" && exec "$0" ../sub/.', FILES, HOME=str(home))
    wait(lambda: drawn(d), "the window")
    settle(d)
    d.press(*cell(0))
    d.key(DELETE)
    wait(lambda: names(home / "sub") == [], "thrown away")
    settle(d)
    d.press(150, 201)
    settle(d)
    x, y = cell(0)
    d.press(x, y, RIGHT)
    settle(d)
    d.press(x + 60, y + 18)
    wait(lambda: names(home / "sub") == ["a.txt"], "put back")


def check_text(d):
    """Text that is copied in the field of a name, or cut, is there for other programs."""
    files(d, "one.txt")
    d.press(*cell(0))
    d.key(F2)
    for keys, want in (((CONTROL, C), "three"), ((CONTROL, X), "four")):
        d.key(CONTROL, A)
        d.type(want)
        d.key(CONTROL, A)
        d.key(*keys)
        settle(d)
        c = d.client()
        device = c.bind("wl_data_device_manager").get_data_device(c.wl_seat)
        w = Window(c, 60, 40, GREEN)
        c.sync()
        offer = c.take(device, "selection")[-1][0]
        assert offer, "nothing was copied"
        r, end = os.pipe()
        offer.receive("text/plain;charset=utf-8", end)
        os.close(end)
        c.sync()
        same(os.read(r, 100).decode(), want, "what was copied")
        w.top.destroy()
        c.close()
        d.do("move 3 300")
        settle(d)


def check_which(d):
    """What is chosen is a file and not a place: a new name or another order gives nothing else to Delete or Enter."""
    home = files(d, "a.txt", "b.txt", "c.txt", "d.txt", "ran.sh")
    (home / "ran.sh").write_text(f"#!/bin/sh\necho started >> {d.dir}/ran\n")
    (home / "ran.sh").chmod(0o755)
    d.press(*cell(0))
    d.key(F2)
    d.type("z.txt")
    d.press(*cell(1))  # b, before a takes the last place
    settle(d)
    d.key(DELETE)
    wait(lambda: not (home / "b.txt").exists(), "the file that was pressed")
    same(names(home), ["c.txt", "d.txt", "ran.sh", "z.txt"], "the others")
    settle(d)
    d.press(*cell(0))
    d.key(F2)
    d.type(".c\n")
    wait(lambda: (home / ".c").exists(), "a name that isn't shown")
    settle(d)
    d.key(DELETE)
    d.key(ENTER)
    settle(d)
    same(names(home), ["d.txt", "ran.sh", "z.txt"], "with nothing chosen")
    # Of one that is chosen with Control and one that is not any more, Open means the first.
    d.do(f"key {CONTROL} 1")
    for k in (1, 0, 0):
        d.press(*cell(k))
    d.do(f"key {CONTROL} 0")
    d.key(ENTER)
    wait(lambda: (d.dir / "ran").exists(), "the one that is chosen")


def check_spaces(d):
    """A name that begins and ends with a space keeps them where nothing is typed."""
    home = files(d, " a .txt ")
    d.press(*cell(0))
    d.key(F2)
    d.key(ENTER)
    settle(d)
    same([p.name for p in home.iterdir()], [" a .txt "], "the name")


def check_into_trash(d):
    """What is cut and pasted into the trash is thrown away, with its note; a copy isn't made there, nor a folder."""
    home = files(d, "a.txt", "b.txt")
    trash = trashed(home, "old")
    d.press(*cell(0))
    d.key(CONTROL, X)
    d.press(150, 201)
    settle(d)
    d.key(CONTROL, N)
    d.key(CONTROL, V)
    wait(lambda: in_trash(trash) == ["a.txt", "old"], "in the trash")
    settle(d)
    d.press(*cell(1))
    d.key(CONTROL, C)
    d.key(CONTROL, V)
    settle(d)
    same(in_trash(trash), ["a.txt", "old"], "after a copy")
    x, y = cell(0)
    d.press(x, y, RIGHT)
    settle(d)
    d.press(x + 60, y + 18)
    wait(lambda: names(home) == ["a.txt", "b.txt"], "put back")


def check_close(d):
    """Closed while it copies, it asks; it goes on, or stops at once and leaves no half."""
    home = files(d, "to/", "large")
    with open(home / "large", "wb") as f:
        f.truncate(1 << 40)  # nothing on the disk, and long to read
    settle(d)
    d.press(*cell(1))
    d.key(CONTROL, C)
    d.press(*cell(0))
    d.press(*cell(0))
    wait(lambda: (d.do("move 400 640"), d.key(CONTROL, V), list((home / "to").iterdir()))[-1], "the copy")
    same([p.name for p in (home / "to").iterdir()], [".copying"], "its name until it is whole")
    p = d.programs[-1]
    d.key(COMMAND, W)
    time.sleep(0.3)
    assert p.poll() is None, "it didn't ask"
    d.press(560, 325)  # Go on
    time.sleep(0.3)
    assert p.poll() is None and list((home / "to").iterdir()), "it didn't go on"
    d.key(COMMAND, W)
    time.sleep(0.3)
    d.press(622, 325)  # Stop
    wait(lambda: p.poll() is not None, "its end")
    same((p.returncode, list((home / "to").iterdir())), (0, []), "what is left")


def check_documents(d):
    """A disk that calls every file a program: a text goes to who opens texts, and only a program starts."""
    home = files(d, "notes.txt", "photo.xyz", COSMO_DESKTOP_APPLICATIONS=str(d.dir / "apps"))
    for f in home.iterdir():
        f.chmod(0o755)
    (d.dir / "apps" / "view.desktop").write_text(
        f"[Desktop Entry]\nName=View\nExec=sh -c 'echo \"$1\" > {d.dir}/viewed' view %f\nMimeType=text/plain;\n")
    settle(d)
    d.press(*cell(0))
    d.key(ENTER)
    wait(lambda: (d.dir / "viewed").exists() and (d.dir / "viewed").read_text(), "the viewer")
    d.press(*cell(1))
    d.key(ENTER)
    settle(d)
    same((d.dir / "viewed").read_text(), f"{home}/notes.txt\n", "what was opened")


def check_search(d):
    """The search leaves the files whose names have it, and the letters that are typed go to a name."""
    home = files(d, *(f"part {i}.log" for i in range(1, 40)), "zoo.txt")
    d.key(CONTROL, F)
    d.type("ZO")
    settle(d)
    d.press(*cell(0))
    d.key(F2)
    d.type("animals\n")
    wait(lambda: "animals" in names(home), "the file that was found")
    d.press(300, 560)
    d.key(CONTROL, F)
    d.key(ESCAPE)
    settle(d)
    d.type("part 3")
    d.key(F2)
    d.type("third\n")
    wait(lambda: "third" in names(home) and "part 3.log" not in names(home), "the file whose name was typed")


def check_others(d):
    """What another program does in the folder shows, and a folder that goes says so."""
    home = files(d, "a.txt")
    before = d.shot().dots
    (home / "b.txt").write_text("b")
    wait(lambda: d.shot().dots != before, "the new file")
    settle(d)
    d.press(*cell(1))
    d.key(F2)
    d.type("c\n")
    wait(lambda: names(home) == ["a.txt", "c"], "it can be chosen")


def check_opens(d):
    """A file goes to the program that says it opens its kind, a program starts by itself, and nothing else does."""
    home = files(d, "a b$(touch x)'.png", "run", COSMO_DESKTOP_APPLICATIONS=str(d.dir / "apps"))
    (home / "run").write_text(f"#!/bin/sh\necho started > {d.dir}/ran\n")
    (home / "run").chmod(0o755)
    (d.dir / "apps" / "view.desktop").write_text(
        f"[Desktop Entry]\nName=View\nExec=sh -c 'echo \"$1\" > {d.dir}/viewed' view %f\nMimeType=image/png;\n")
    settle(d)
    time.sleep(1.1)
    d.press(*cell(0))
    d.key(ENTER)
    wait(lambda: (d.dir / "viewed").exists() and (d.dir / "viewed").read_text(), "the viewer")
    same((d.dir / "viewed").read_text(), f"{home}/a b$(touch x)'.png\n", "what it was given")
    d.press(*cell(1))
    d.press(*cell(1))
    wait(lambda: (d.dir / "ran").exists(), "the program")


def check_many(d):
    """A folder of ten thousand files opens, scrolls and searches without a wait."""
    home = files(d, "many/")
    for i in range(10000):
        (home / "many" / f"file {i}").touch()
    started = time.time()
    d.press(*cell(0))
    d.key(ENTER)
    settle(d)
    d.key(END)
    d.key(F2)
    d.type("last\n")
    wait(lambda: (home / "many" / "last").exists(), "the last file")
    assert not (home / "many" / "file 9999").exists()
    assert time.time() - started < 6, time.time() - started


if __name__ == "__main__":
    FILES = os.path.abspath(sys.argv[1])
    sys.exit(run(sys.argv[2], sys.argv[3], checks_of(globals()), sys.argv[4:], "files"))
