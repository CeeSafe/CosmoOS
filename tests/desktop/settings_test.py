#!/usr/bin/env python3
"""Settings, on this computer: what is chosen in its window is kept in the person's file, and the desktop and its
programs follow it.

    settings_test.py SETTINGS DESKTOP FONTS [CHECK...]
"""
import os
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from desktop_test import GREEN, LEFT, checks_of, find, run, same  # noqa: E402
from files_test import settle, wait  # noqa: E402
from wl import Window  # noqa: E402

SETTINGS = ""
# The window is 740 by 500 on a desktop of 1000 by 700.
X, Y = 130, 91


def settings(d, page=0):
    p = d.start(SETTINGS)
    wait(lambda: d.shot().at(X + 60, Y + 480) == (0xee, 0xf3, 0xf6), "the window")
    if page:
        d.press(X + 90, Y + 28 + 32 * page)
        settle(d)
    return p


def kept(d):
    """The file's lines that say something."""
    path = d.dir / "choices"
    lines = path.read_text().split("\n") if path.exists() else []
    return dict(line.split("=", 1) for line in lines if line.find("=") > 0)


def check_look(d):
    """Dark, another colour and a larger dock: kept, and the title bar, the window and the dock follow."""
    settings(d)
    d.press(X + 530, Y + 101)
    wait(lambda: kept(d).get("look") == "dark", "the file")
    wait(lambda: d.shot().at(X + 300, Y - 10) == (0x2a, 0x37, 0x45) and d.shot().at(X + 60, Y + 480) == (0x20, 0x2c, 0x38), "dark")
    d.press(X + 594, Y + 143)
    wait(lambda: kept(d)["accent"] == "8e5bd0", "the colour")
    settle(d)
    same(d.shot().at(X + 20, Y + 30), (0x8e, 0x5b, 0xd0), "the page's own line")
    before, wallpaper = d.shot().at(500, 604), d.shot().at(300, 604)
    d.do(f"move {X + 586} {Y + 213}", f"button {LEFT} 1", f"move {X + 640} {Y + 230}", f"move {X + 720} {Y + 220}", f"button {LEFT} 0")
    wait(lambda: kept(d)["dock"] == "80", "the dock's size")
    wait(lambda: d.shot().at(500, 604) != before, "the dock comes higher")
    same(d.shot().at(300, 604), wallpaper, "beside the dock")


def check_keys(d):
    """Another layout, chosen here or in the menu bar, is every window's; a held key repeats as was asked."""
    settings(d, 1)
    client = d.client()
    keyboard = client.wl_seat.get_keyboard()
    client.sync()
    client.take(keyboard)
    d.press(X + 650, Y + 188)  # Deutsch
    wait(lambda: kept(d).get("keys") == "de", "the file")

    def keymap():
        client.sync()
        got = client.take(keyboard, "keymap")
        return os.pread(got[-1][1], 100000, 0).decode() if got else ""
    text = wait(keymap, "a keymap")
    assert "Deutsch" in text or "de" in text.split("xkb_symbols")[1][:40], text[-300:]
    d.do(f"move {X + 560} {Y + 306}", f"button {LEFT} 1", f"move {X + 300} {Y + 306}", f"button {LEFT} 0")
    wait(lambda: kept(d)["repeat-after"] == "150", "how soon")

    def repeat():
        client.sync()
        return client.take(keyboard, "repeat_info")
    same(wait(repeat, "how it repeats")[-1], [30, 150], "what windows are told")


def check_pointer(d):
    """The pointer's speed and the way of the wheel."""
    settings(d, 2)
    d.do(f"move {X + 580} {Y + 81}", f"button {LEFT} 1", f"move {X + 730} {Y + 81}", f"button {LEFT} 0")
    wait(lambda: kept(d).get("pointer-speed") == "300", "the file")
    d.press(X + 682, Y + 124)
    wait(lambda: kept(d)["natural-scrolling"] == "yes", "the wheel")
    time.sleep(1.2)
    client = d.client()
    Window(client, 300, 200, GREEN)
    x, y = find(d.shot(), GREEN)[:2]
    pointer = client.wl_seat.get_pointer()
    d.move(x + 50, y + 50)
    client.sync()
    client.take(pointer)
    d.do("by 10 -5", "wheel 1")
    client.sync()
    same([e[1:] for e in client.take(pointer, "motion")], [[80, 35]], "a mouse's way")
    same([e[1:] for e in client.take(pointer, "axis")], [[0, -15]], "the wheel, turned round")


def check_start(d):
    """The desktop starts with a login where that is chosen: a line that the system's profile looks for."""
    settings(d, 5)
    d.press(X + 683, Y + 74)
    wait(lambda: kept(d).get("start") == "yes", "the file")
    assert "start=yes" in (d.dir / "choices").read_text().split("\n")
    d.press(X + 683, Y + 74)
    wait(lambda: kept(d)["start"] == "no", "not any more")


def check_ends(d):
    """Values that the file may have and no line here reaches are shown at its end, and stay until one is chosen."""
    (d.dir / "choices").write_text("pointer-speed=20\nrepeat-after=100\nrepeat-every=10\ndock=32\n")
    p = settings(d)
    for page in (1, 2, 0):
        d.press(X + 90, Y + 28 + 32 * page)
        settle(d)
        assert p.poll() is None, f"page {page}: it ended"
    same(kept(d)["pointer-speed"], "20", "the file")


def check_lines(d):
    """Notes and lines of the file that nobody here knows stay, and a file that is a link stays one."""
    (d.dir / "real").write_text("# mine\nlook=dark\nother=7\n  dock = 32\nlook=light\n")
    (d.dir / "choices").symlink_to("real")
    settings(d)
    d.press(X + 594, Y + 143)  # a colour
    wait(lambda: "accent=" in (d.dir / "real").read_text(), "a choice")
    lines = (d.dir / "real").read_text().split("\n")
    same((lines[0], lines[2], lines[3], len([x for x in lines if x.startswith("look=")])), ("# mine", "other=7", "dock=32", 1), "the file")
    assert "look=light" in lines, lines
    assert (d.dir / "choices").is_symlink()


def check_file(d):
    """A file with nonsense in it, or none, is the usual; one that another program writes is followed."""
    path = d.dir / "choices"
    path.write_text("look=purple\naccent=zz\ndock=9999999999999\nkeys=xx\nrepeat-every=0\n=\n")
    settings(d, 1)
    d.press(X + 650, Y + 145)
    wait(lambda: kept(d) == {"look": "light", "accent": "0e9fa8", "dock": "48", "keys": "gb", "repeat-after": "400", "repeat-every": "10",
                             "pointer-speed": "100", "natural-scrolling": "no", "start": "no"}, "a file made good")
    path.write_text("look=dark\n")
    wait(lambda: d.shot().at(X + 60, Y + 480) == (0x20, 0x2c, 0x38), "what another program wrote")


if __name__ == "__main__":
    SETTINGS = os.path.abspath(sys.argv[1])
    sys.exit(run(sys.argv[2], sys.argv[3], checks_of(globals()), sys.argv[4:], "settings"))
