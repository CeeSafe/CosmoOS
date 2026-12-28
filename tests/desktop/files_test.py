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
from desktop_test import RIGHT, checks_of, run, same  # noqa: E402

FILES = ""
CONTROL, SHIFT, ENTER, ESCAPE, F2, DELETE, HOME, END, BACKSPACE = 29, 42, 28, 1, 60, 111, 102, 107, 14
A, C, F, H, N, V, X = 30, 46, 33, 35, 49, 47, 45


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
