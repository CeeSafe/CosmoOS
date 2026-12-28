#!/usr/bin/env python3
"""The desktop on this computer: its windows, its bars, the pointer and the keys, as programs and people meet them.

    desktop_test.py PROGRAM FONTS [CHECK...]

PROGRAM is cosmo-desktop built for this computer, FONTS the directory of its fonts. It runs with a picture in memory
(desktop/session/src/screen.cee); this test moves the pointer, presses keys, opens windows (wl.py) and looks at the
picture. Each check has a desktop of its own.
"""
import os
import random
import resource
import socket
import struct
import subprocess
import sys
import tempfile
import time
import traceback
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from wl import Client, Picture, Window  # noqa: E402

BAR, MENU = 38, 30
LEFT, RIGHT = 272, 273
WHITE, RED, GREEN, BLUE = 0xffffffff, 0xffff0000, 0xff00ff00, 0xff0000ff
APP = """[Desktop Entry]
Name={name}
Exec={run}
X-Cosmo-Symbol={symbol}
X-Cosmo-Colors=4CC3DD,2183A8
X-Cosmo-Dock=true
"""


PLAIN = {c: first + i for first, row in ((2, "1234567890-="), (16, "qwertyuiop[]"), (30, "asdfghjkl;'`"), (43, "\\zxcvbnm,./"))
         for i, c in enumerate(row)} | {" ": 57, "\n": 28}
SHIFTED = dict(zip('!@#$%^&*()_+{}:"~|<>?', (2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 26, 27, 39, 40, 41, 43, 51, 52, 53)))


class Shot:
    def __init__(self, path):
        data = Path(path).read_bytes()
        head, size, most, self.dots = data.split(b"\n", 3)
        assert head == b"P6" and most == b"255", data[:20]
        self.w, self.h = map(int, size.split())

    def at(self, x, y):
        i = (y * self.w + x) * 3
        return tuple(self.dots[i:i + 3])

    def row(self, y):
        return self.dots[y * self.w * 3:(y + 1) * self.w * 3]


class Desktop:
    def __init__(self, program, fonts, directory, size=(1000, 700)):
        self.dir = Path(directory)
        (self.dir / "apps").mkdir()
        for name, symbol in (("Files", "folder.fill"), ("Terminal", "gearshape.fill")):
            (self.dir / "apps" / f"{name.lower()}.desktop").write_text(
                APP.format(name=name, symbol=symbol, run=f"touch {self.dir}/started-{name}"))
        (self.dir / "apps" / "hidden.desktop").write_text("[Desktop Entry]\nName=Hidden\nExec=x\nNoDisplay=true\n")
        self.log = open(self.dir / "log", "w+")
        self.process = subprocess.Popen(
            [program], stdout=self.log, stderr=self.log, stdin=subprocess.DEVNULL,
            env={"PATH": os.environ["PATH"], "HOME": directory, "XDG_RUNTIME_DIR": directory, "COSMO_DESKTOP_SCREEN": "%dx%d" % size,
                 "COSMO_DESKTOP_CONTROL": f"{directory}/control", "COSMO_DESKTOP_APPLICATIONS": f"{directory}/apps",
                 "COSMO_DESKTOP_FONTS": fonts, "COSMO_DESKTOP_CHOICES": f"{directory}/choices"})
        self.fonts = fonts
        self.programs = []
        self.control = socket.socket(socket.AF_UNIX)
        for _ in range(200):
            try:
                self.control.connect(f"{directory}/control")
                break
            except OSError:
                assert self.process.poll() is None, "it ended: " + self.said()
                time.sleep(0.02)
        self.control.settimeout(30)
        self.path = f"{directory}/wayland-0"

    def start(self, *command, **environment):
        """A program of the desktop's own, with its window up. It sees no disk of this computer: a press can go wrong."""
        (self.dir / "mounts").touch()
        said = open(self.dir / f"program{len(self.programs)}", "w+")
        p = subprocess.Popen(command, stdout=said, stderr=said, stdin=subprocess.DEVNULL, env={
            "PATH": os.environ["PATH"], "HOME": str(self.dir), "XDG_RUNTIME_DIR": str(self.dir), "COSMO_DESKTOP_FONTS": self.fonts,
            "COSMO_DESKTOP_CHOICES": str(self.dir / "choices"), "COSMO_DESKTOP_MOUNTS": str(self.dir / "mounts"), **environment})
        self.programs.append(p)
        return p

    def type(self, text):
        """The keys of a US keyboard that write this."""
        for c in text:
            if c in PLAIN:
                self.key(PLAIN[c])
            elif c.lower() in PLAIN:
                self.key(42, PLAIN[c.lower()])
            else:
                self.key(42, SHIFTED[c])

    def said(self):
        self.log.seek(0)
        return self.log.read()

    def do(self, *lines):
        for line in lines:
            self.control.sendall((line + "\n").encode())
            if self.control.recv(16) != b"ok\n":
                raise AssertionError(f"it did not answer to '{line}': {self.said()}")

    def move(self, x, y):
        self.do(f"move {x} {y}")

    def press(self, x, y, button=LEFT):
        self.do(f"move {x} {y}", f"button {button} 1", f"button {button} 0")

    def drag(self, x, y, to_x, to_y):
        self.do(f"move {x} {y}", f"button {LEFT} 1", f"move {(x + to_x) // 2} {(y + to_y) // 2}", f"move {to_x} {to_y}",
                f"button {LEFT} 0")

    def key(self, *numbers):
        for n in numbers:
            self.do(f"key {n} 1")
        for n in reversed(numbers):
            self.do(f"key {n} 0")

    def shot(self):
        self.do(f"shot {self.dir}/shot")
        return Shot(self.dir / "shot")

    def client(self):
        return Client(self.path)

    def alive(self):
        c = self.client()
        c.sync()
        c.close()
        assert self.process.poll() is None, self.said()

    def end(self):
        for p in self.programs:
            if p.poll() is None:
                p.kill()
            p.wait()
        if self.process.poll() is None:
            self.control.sendall(b"quit\n")
        rc = self.process.wait(20)
        assert rc == 0, f"it ended with {rc}: {self.said()}"


def find(shot, color, step=1):
    """The rectangle around all dots of a colour (0xAARRGGBB): x, y, and the last of each."""
    want = bytes((color >> 16 & 255, color >> 8 & 255, color & 255))
    xs, ys = [], []
    for y in range(0, shot.h, step):
        row = shot.dots[y * shot.w * 3:(y + 1) * shot.w * 3]
        at = row.find(want)
        while at >= 0 and at % 3:
            at = row.find(want, at + 1)
        if at < 0:
            continue
        last = row.rfind(want)
        while last % 3:
            last = row.rfind(want, 0, last + 2)
        xs += [at // 3, last // 3]
        ys.append(y)
    return (min(xs), min(ys), max(xs), max(ys)) if xs else None


def same(a, b, what):
    assert a == b, f"{what}: {a!r}, not {b!r}"


# ---- The checks ----

def check_bars(d):
    """The menu bar and the dock are there; a menu opens on a press and goes with Escape and with a press elsewhere."""
    same(oct(os.stat(d.dir / "wayland-0").st_mode & 0o777), "0o600", "who may connect")
    first = d.shot()
    assert first.at(400, 10) != first.at(400, 60), "no menu bar"
    assert first.at(500, 640) != first.at(100, 640), "no dock"
    sky = [first.at(30, y) for y in range(MENU + 2, 480)]
    assert all(abs(p - q) < 8 for a, b in zip(sky, sky[1:]) for p, q in zip(a, b)), "the sky of the wallpaper has an edge"
    for away in ("escape", "press"):
        d.press(24, 15)
        d.move(500, 300)
        opened = d.shot()
        assert opened.at(150, 60) != first.at(150, 60), "no menu"
        d.key(1) if away == "escape" else d.press(500, 300)
        d.move(500, 300)
        same(d.shot().at(150, 60), first.at(150, 60), f"after {away} the menu's place")


def check_window(d):
    """A window: its title bar, its round corners, its shadow, and its place in the middle."""
    empty = d.shot()
    c = d.client()
    w = Window(c, 400, 200, GREEN)
    s = d.shot()
    x, y, right, bottom = find(s, GREEN)
    same((right - x + 1, bottom - y + 1), (400, 200), "its size")
    same(x, (1000 - 400) // 2, "its left edge")
    assert s.at(x + 200, y - 5) not in ((0, 255, 0), empty.at(x + 200, y - 5)), "no title bar"
    same(s.at(x, bottom), s.at(x, bottom), "")
    assert s.at(x, bottom) != (0, 255, 0), "its corner is not round"
    assert sum(s.at(x + 200, bottom + 6)) < sum(empty.at(x + 200, bottom + 6)), "no shadow"
    same(s.at(x - 60, y), empty.at(x - 60, y), "far from it the picture")
    w.surface.attach(None, 0, 0)
    w.surface.commit()
    c.sync()
    d.move(5, 300)
    same(d.shot().at(x + 200, y + 100), empty.at(x + 200, y + 100), "where it was")


def check_move(d):
    """A window follows its title bar, never under the menu bar, and a second press zooms it and back."""
    c = d.client()
    w = Window(c, 300, 200, GREEN)
    x, y, _, _ = find(d.shot(), GREEN)
    d.drag(x + 150, y - 10, x + 50, y + 90)
    same(find(d.shot(), GREEN)[:2], (x - 100, y + 100), "after a drag")
    d.drag(x + 50, y + 90, x + 50, 2)
    same(find(d.shot(), GREEN)[1], MENU + BAR, "at the top")
    d.press(x + 60, MENU + 20)
    d.press(x + 60, MENU + 20)
    told = w.follow()
    same(told[0], 1000, "the width of a zoomed window")
    assert told[2] == {1, 4}, told
    d.press(600, MENU + 20)
    d.press(600, MENU + 20)
    same(w.follow()[:2], (300, 200), "zoomed back")
    x, y, _, _ = find(d.shot(), GREEN)
    d.press(x + 150, y - 10)
    d.press(x + 150, y - 10)
    same(w.follow()[0], 1000, "zoomed again")
    d.do(f"move 500 {MENU + 20}", f"button {LEFT} 1", "move 520 200")
    same(w.follow()[:2], (300, 200), "dragged, it is small again")
    d.do(f"button {LEFT} 0")
    x, y, right, _ = find(d.shot(), GREEN)
    assert x < 520 < right and y == 200 + 18, (x, y, right)
    # Held by its title bar it is made to fill the screen, by a key: the hand has nothing any more.
    w.top.set_maximized()
    same(w.follow()[0], 1000, "zoomed by itself")
    time.sleep(0.4)  # so that the press is not the second of two
    d.do(f"move 500 {MENU + 20}", f"button {LEFT} 1")
    d.key(125, 33)
    d.move(520, 300)
    same(w.follow()[:2], (1000, 700), "the whole screen")
    d.do(f"button {LEFT} 0")
    d.move(530, 310)
    same(find(d.shot(), GREEN), (0, 0, 999, 699), "it stays there")


def check_resize(d):
    """Edges and corners resize; the edge that is not pulled stays, also while the client is behind."""
    c = d.client()
    w = Window(c, 300, 200, GREEN)
    w.top.set_min_size(200, 150)
    w.surface.commit()
    c.sync()
    x, y, right, bottom = find(d.shot(), GREEN)
    d.do(f"move {right + 3} {bottom + 3}", f"button {LEFT} 1", f"move {right + 43} {bottom + 23}")
    told = w.follow()
    same((told[0], told[1]), (340, 220), "what a corner asks for")
    assert 3 in told[2], "not said to be resizing"
    d.do(f"button {LEFT} 0")
    assert 3 not in w.follow()[2], "still resizing"
    same(find(d.shot(), GREEN)[:2], (x, y), "the corner that stays")
    d.do(f"move {x - 3} {y + 60}", f"button {LEFT} 1", f"move {x + 57} {y + 60}")
    w.follow()
    same(find(d.shot(), GREEN), (x + 60, y, x + 339, y + 219), "pulled at the left")
    d.do(f"move {x + 400} {y + 60}")
    same(w.follow()[0], 200, "its least width")
    d.do(f"button {LEFT} 0")
    # A size that it takes by itself is its size from then on.
    w.follow()
    w.paint(500, 300)
    w.follow()
    Window(d.client(), 100, 50, RED)
    same(w.follow()[:2], (500, 300), "what it is told when another comes in front")


def check_focus(d):
    """A press brings a window up and gives it the keys, and only it hears them."""
    a, b = d.client(), d.client()
    one, two = Window(a, 300, 200, GREEN, "One"), Window(b, 300, 200, RED, "Two")
    ka, kb = a.wl_seat.get_keyboard(), b.wl_seat.get_keyboard()
    a.sync(), b.sync()
    assert not a.take(ka, "enter") and len(b.take(kb, "enter")) == 1, "the newest has the keys"
    d.key(30)
    b.sync(), a.sync()
    same([k[2:] for k in b.take(kb, "key")], [[30, 1], [30, 0]], "the key")
    assert not a.take(ka, "key"), "the other heard it"
    x, y, _, _ = find(d.shot(), GREEN)
    d.press(x + 5, y + 5)
    a.sync(), b.sync()
    same(len(a.take(ka, "enter")), 1, "enter")
    same(len(b.take(kb, "leave")), 1, "leave")
    same(find(d.shot(), GREEN)[2], x + 299, "it is on top")
    d.do("key 42 1", "key 30 1", "key 30 0", "key 42 0")
    a.sync()
    held = [m[1] for m in a.take(ka, "modifiers")]
    assert 1 in held and held[-1] == 0, held
    assert 4 in one.follow()[2] and 4 not in two.follow()[2], "who is in front"
    # The keys come with those that are down.
    d.do("key 42 1", "key 30 1")
    d.press(find(d.shot(), RED)[0] + 5, find(d.shot(), RED)[1] + 5)
    b.sync()
    same([struct.unpack(f"{len(m[2]) // 4}I", m[2]) for m in b.take(kb, "enter")], [(42, 30)], "the keys that are down")
    d.do("key 30 0", "key 42 0")
    b.sync()
    same([k[2:] for k in b.take(kb, "key")], [[30, 0], [42, 0]], "their going up")
    keymap = a.take(ka, "keymap")[0]
    text = os.pread(keymap[1], keymap[2], 0)
    assert text.startswith(b"xkb_keymap") and text.endswith(b"\0"), text[:40]
    # A window that the desktop's own keys bring hears nothing of the one that did it, down or up.
    a.sync(), b.sync()
    a.take(ka), b.take(kb)
    d.key(125, 15)
    a.sync()
    same([struct.unpack(f"{len(m[2]) // 4}I", m[2]) for m in a.take(ka, "enter")], [(125,)], "the keys down after Super Tab")
    same([k[2:] for k in a.take(ka, "key")], [[125, 0]], "and those that go up")


def check_pointer(d):
    """The pointer's events: enter, places in the surface, buttons, the wheel, and a drag that leaves the window."""
    c = d.client()
    w = Window(c, 300, 200, GREEN)
    d.move(3, 300)
    p = c.wl_seat.get_pointer()
    x, y, right, _ = find(d.shot(), GREEN)
    d.move(x + 10, y + 20)
    d.move(x + 11, y + 22)
    c.sync()
    same([e[2:] for e in c.take(p, "enter")], [[10.0, 20.0]], "enter")
    same([e[1:] for e in c.take(p, "motion")], [[11.0, 22.0]], "motion")
    d.do(f"button {LEFT} 1", f"move {right + 50} {y + 5}", f"button {LEFT} 0", f"move {right + 60} {y + 5}")
    c.sync()
    same([e[2:] for e in c.take(p, "button")], [[LEFT, 1], [LEFT, 0]], "buttons")
    same([e[1:] for e in c.take(p, "motion")][0], [349.0, 5.0], "a drag outside")
    same(len(c.take(p, "leave")), 1, "it leaves with the button up")
    d.do(f"move {x + 10} {y + 20}", "wheel 2")
    c.sync()
    same([e[1:] for e in c.take(p, "axis")], [[0, 30.0]], "the wheel")
    assert w


def check_knobs(d):
    """The title bar's three buttons, and the dock and the menu that bring a hidden window back."""
    c = d.client()
    w = Window(c, 300, 200, GREEN, app="files")
    x, y, _, _ = find(d.shot(), GREEN)
    d.press(x + 20, y - BAR + 19)
    c.sync()
    same(len(c.take(w.top, "close")), 1, "close")
    d.do(f"move {x + 20} {y - BAR + 19}", f"button {LEFT} 1", f"move {x + 120} {y - BAR + 19}", f"button {LEFT} 0")
    c.sync()
    assert not c.take(w.top, "close"), "a press that slides off is none"
    d.press(x + 60, y - BAR + 19)
    same(w.follow()[0], 1000, "zoom")
    d.press(60, MENU + 19)
    same(w.follow()[:2], (300, 200), "and back")
    d.press(x + 40, y - BAR + 19)
    assert find(d.shot(), GREEN) is None, "it is hidden"
    dock = 443
    d.press(dock, 650)
    assert find(d.shot(), GREEN), "the dock brings it"
    d.press(dock, 650)
    assert find(d.shot(), GREEN) is None, "and hides it"
    d.key(125, 15)
    assert find(d.shot(), GREEN) is None, "Super Tab leaves hidden windows"


def check_stray(d):
    """A program that no file of the desktop's list speaks of has a place in the dock while it has a window."""
    without = d.shot()
    c = d.client()
    w = Window(c, 300, 200, GREEN, app="org.example.paint")
    x, y, _, _ = find(d.shot(), GREEN)
    d.press(x + 40, y - BAR + 19)
    assert find(d.shot(), GREEN) is None, "it is hidden"
    d.press(532, 650)
    assert find(d.shot(), GREEN), "the dock brings it"
    w.top.destroy()
    w.xdg.destroy()
    w.surface.destroy()
    c.sync()
    d.move(20, 400)
    assert d.shot().row(650) == without.row(650), "the dock without it"


def check_full(d):
    """A window that fills the screen has no bars over it, and its place back afterwards."""
    c = d.client()
    w = Window(c, 300, 200, GREEN)
    before = find(d.shot(), GREEN)
    w.top.set_fullscreen(None)
    told = w.follow()
    same(told[:2], (1000, 700), "the size of the screen")
    assert 2 in told[2], told
    d.move(500, 300)
    same(find(d.shot(), GREEN), (0, 0, 999, 699), "all of it")
    d.key(125, 33)
    same(w.follow()[:2], (300, 200), "its own size")
    same(find(d.shot(), GREEN), before, "its own place")


def popup(c, parent, w, h, anchor, edge, gravity, adjust, color, up=None):
    place = c.xdg_wm_base.create_positioner()
    place.set_size(w, h)
    place.set_anchor_rect(*anchor)
    place.set_anchor(edge)
    place.set_gravity(gravity)
    place.set_constraint_adjustment(adjust)
    surface = c.wl_compositor.create_surface()
    xdg = c.xdg_wm_base.get_xdg_surface(surface)
    pop = xdg.get_popup(up or parent.xdg, place)
    surface.commit()
    c.sync()
    at = c.take(pop, "configure")[-1]
    xdg.ack_configure(c.take(xdg, "configure")[-1][0])
    picture = Picture(c, w, h, color)
    surface.attach(picture.buffer, 0, 0)
    surface.commit()
    c.sync()
    return pop, at, surface, xdg


def check_popup(d):
    """A menu of a program: where its positioner says, turned over at the screen's edge, and gone with a press outside."""
    c = d.client()
    w = Window(c, 300, 200, GREEN)
    x, y, right, bottom = find(d.shot(), GREEN)
    pop, at, _, _ = popup(c, w, 100, 80, (10, 10, 50, 20), 6, 8, 0, RED)
    same(at, [10, 30, 100, 80], "below its anchor")
    same(find(d.shot(), RED), (x + 10, y + 30, x + 109, y + 109), "on the screen")
    k = c.wl_seat.get_keyboard()
    pop.grab(c.wl_seat, 1)
    c.sync()
    same(len(c.take(k, "enter")) >= 1, True, "the menu has the keys")
    d.press(x - 100, y)
    c.sync()
    same(len(c.take(pop, "popup_done")), 1, "a press outside")
    assert find(d.shot(), RED) is None, "still there"
    d.drag(x + 150, y - 10, x + 150, 500)
    x, y, right, bottom = find(d.shot(), GREEN)
    _, at, _, _ = popup(c, w, 100, 80, (10, 160, 50, 20), 6, 8, 8, BLUE)
    same(at[1], 80, "turned over at the bottom")
    _, at, _, _ = popup(c, w, 100, 80, (10, 160, 50, 20), 6, 8, 2, RED)
    same(at[1] + y + 80, 700, "slid up")


def check_popups(d):
    """Menus on menus, moved as far as numbers go, and in a ring: the desktop places what it can and stays."""
    c = d.client()
    w = Window(c, 300, 200, GREEN)
    x, y, _, _ = find(d.shot(), GREEN)
    d.move(x + 5, y + 5)
    ups, pops = [w.xdg], []
    for i in range(40):
        pop, _, _, xdg = popup(c, w, 40, 40, (0, 0, 1, 1), 0, 8, 0, RED, up=ups[-1])
        ups.append(xdg)
        pops.append(pop)
    far = c.xdg_wm_base.create_positioner()
    far.set_size(40, 40)
    far.set_anchor_rect(16384, 16384, 16384, 1)
    far.set_anchor(8)
    far.set_gravity(8)
    far.set_offset(16384, 16384)
    for pop in pops:
        pop.reposition(far, 1)
    c.wl_seat.get_pointer()
    c.sync()
    d.shot()
    # A ring: B is a menu of A, whose window goes, and which then is a menu of B.
    a = Window(c, 100, 50, BLUE)
    b, _, _, bx = popup(c, a, 20, 20, (0, 0, 1, 1), 0, 8, 0, RED)
    a.top.destroy()
    popup_of = c.xdg_wm_base.create_positioner()
    popup_of.set_size(20, 20)
    popup_of.set_anchor_rect(0, 0, 1, 1)
    a.xdg.get_popup(bx, popup_of)
    a.surface.attach(a.picture.buffer, 0, 0)
    a.surface.commit()
    c.sync()
    d.shot()
    d.alive()


def check_apart(d):
    """A program behind the others cannot take the keys with a menu, the pointer with a move, or what is copied."""
    good, bad = d.client(), d.client()
    behind = Window(bad, 200, 100, RED)
    k, p = good.wl_seat.get_keyboard(), good.wl_seat.get_pointer()
    kb = bad.wl_seat.get_keyboard()
    Window(good, 300, 200, GREEN)
    x, y, _, _ = find(d.shot(), GREEN)
    bad.sync(), bad.take(kb)
    for hidden in (False, True):
        if hidden:
            behind.top.set_minimized()
        pop, _, _, _ = popup(bad, behind, 20, 20, (0, 0, 1, 1), 0, 8, 0, BLUE)
        pop.grab(bad.wl_seat, 0)
        bad.sync()
        same(len(bad.take(pop, "popup_done")), 1, "a menu that takes the keys, of a program that has not got them")
        good.take(k)
        d.key(30)
        good.sync(), bad.sync()
        same(len(good.take(k, "key")), 2, "the keys go where they went")
        assert not bad.take(kb), "the program behind heard them"
    d.move(x + 20, y + 20)
    d.do(f"button {LEFT} 1")
    good.sync(), good.take(p)
    behind.top.move(bad.wl_seat, 0)
    behind.top.resize(bad.wl_seat, 0, 8)
    bad.sync()
    d.do(f"move {x + 50} {y + 50}", f"button {LEFT} 0")
    good.sync()
    same([e[1:] for e in good.take(p, "motion")], [[50.0, 50.0]], "a drag goes on")
    same([e[3] for e in good.take(p, "button")], [0], "and ends where it began")
    manager = bad.bind("wl_data_device_manager")
    source = manager.create_data_source()
    source.offer("text/plain")
    manager.get_data_device(bad.wl_seat).set_selection(source, 0)
    bad.sync()
    same(len(bad.take(source, "cancelled")), 1, "what the program behind says is copied")
    # A menu that has the keys gives them up when another program comes in front.
    pop, _, _, _ = popup(good, Window(good, 300, 200, GREEN), 20, 20, (0, 0, 1, 1), 0, 8, 0, BLUE)
    pop.grab(good.wl_seat, 0)
    good.sync()
    assert not good.take(pop, "popup_done"), "the front program's menu"
    Window(d.client(), 100, 50, RED)
    good.sync()
    same(len(good.take(pop, "popup_done")), 1, "its menu goes with the keys")


def files_of(d):
    return len(os.listdir(f"/proc/{d.process.pid}/fd"))


def memory_of(d):
    """In MiB."""
    return int(Path(f"/proc/{d.process.pid}/statm").read_text().split()[1]) * os.sysconf("SC_PAGE_SIZE") >> 20


def ended(c):
    """The desktop has let this client go."""
    try:
        c.sock.settimeout(30)
        c.sync()
    except (ConnectionError, BrokenPipeError):
        return True
    return False


def check_share(d):
    """One program gets so much of the desktop's files and memory and no more, and gives it back when it goes."""
    good = d.client()
    Window(good, 200, 100, GREEN)
    f = os.memfd_create("x")
    os.ftruncate(f, 16000 * 1200 * 4)
    before, memory = files_of(d), memory_of(d)
    for turn in range(60):
        # A number that is in use, for something that has a file and for something that has a picture.
        c = d.client()
        if turn % 2:
            c.raw(c.wl_shm.number, 0, struct.pack("=Ii", 1, 4096), [f])
        else:
            s = c.wl_compositor.create_surface()
            s.attach(c.wl_shm.create_pool(f, 16000 * 1200 * 4).create_buffer(0, 1200, 16000, 4800, 1), 0, 0)
            s.commit()
            c.raw(1, 0, struct.pack("=I", s.number))
        assert ended(c), "a number in use"
        c.close()
        good.sync()
    same(files_of(d), before, "files after 60 programs have gone")
    assert memory_of(d) < memory + 200, f"{memory_of(d)} MiB, and {memory} before"
    # As many files, windows and surfaces as anyone needs, and then the end.
    many = {
        "files": lambda c: [c.wl_shm.create_pool(f, 4096) for _ in range(300)],
        "windows": lambda c: [c.xdg_wm_base.get_xdg_surface(c.wl_compositor.create_surface()).get_toplevel() for _ in range(300)],
        "surfaces": lambda c: [c.wl_compositor.create_surface() for _ in range(5000)],
        "regions": lambda c: [c.wl_compositor.create_region() for _ in range(5000)],
        "sources": lambda c: [c.bind("wl_data_device_manager").create_data_source() for _ in range(300)],
    }
    for what, act in many.items():
        c = d.client()
        try:
            act(c)
        except (BrokenPipeError, ConnectionResetError):
            pass
        assert ended(c), f"it goes on with too many {what}"
        good.sync()
    # The same number of them, one after the other, is none too many.
    c = d.client()
    for _ in range(600):
        pool = c.wl_shm.create_pool(f, 4096)
        c.sync()
        pool.destroy()
        c.wl_compositor.create_region().destroy()
        c.wl_compositor.create_surface().destroy()
    c.sync()
    # Answers that are not read: many kinds of what is copied, for as many devices as fit in a second, and files.
    c = d.client()
    Window(c, 100, 50, RED)
    manager = c.bind("wl_data_device_manager")
    source = manager.create_data_source()
    for i in range(64):
        source.offer("k" * 250)
    manager.get_data_device(c.wl_seat).set_selection(source, 0)
    c.sync()
    c.sock.settimeout(5)
    try:
        for _ in range(4000):
            manager.get_data_device(c.wl_seat)
            c.wl_seat.get_keyboard()
    except (OSError, TimeoutError):
        pass
    good.sync()
    assert memory_of(d) < memory + 200, f"{memory_of(d)} MiB, and {memory} before"
    assert files_of(d) < before + 300, f"{files_of(d)} files"
    assert ended(c), "it goes on without reading"


def check_accept(d):
    """More programs than the system has files for: the desktop does not spin, and lets them in when it can."""
    good = d.client()
    Window(good, 200, 100, GREEN)
    resource.prlimit(d.process.pid, resource.RLIMIT_NOFILE, (files_of(d) + 3, 4096))
    waiting = []
    for _ in range(8):
        s = socket.socket(socket.AF_UNIX)
        s.connect(d.path)
        waiting.append(s)

    def ticks():
        return sum(map(int, Path(f"/proc/{d.process.pid}/stat").read_text().rsplit(")", 1)[1].split()[11:13]))
    time.sleep(0.3)
    before = ticks()
    time.sleep(1)
    assert ticks() - before < 30, f"{ticks() - before} hundredths of a second of work in one"
    good.sync()
    for s in waiting:
        s.close()
    time.sleep(1.2)
    d.alive()


def check_turns(d):
    """A program that asks for much work at once does not hold up another."""
    good = d.client()
    Window(good, 200, 100, GREEN)

    def wait():
        started = time.time()
        good.sync()
        return time.time() - started
    c = d.client()
    s = c.wl_compositor.create_surface()
    f = os.memfd_create("big")
    os.ftruncate(f, 16000 * 1200 * 4)
    b = c.wl_shm.create_pool(f, 16000 * 1200 * 4).create_buffer(0, 1200, 16000, 4800, 1)
    c.sock.sendall((struct.pack("=IIIii", s.number, 20 << 16 | 1, b.number, 0, 0) + struct.pack("=IIiiii", s.number, 24 << 16 | 9, 0, 0, 1200, 16000)
                    + struct.pack("=II", s.number, 8 << 16 | 6)) * 300)
    time.sleep(0.05)
    took = wait()
    assert took < 2, f"{took:.1f} s behind large pictures"
    c.close()
    c = d.client()
    c.sub, view = c.bind("wl_subcompositor"), c.bind("wp_viewporter")
    w = Window(c, 300, 200, RED)
    dot = Picture(c, 1, 1, 0x01000000, form=0)
    for _ in range(600):
        s = c.wl_compositor.create_surface()
        c.sub.get_subsurface(s, w.surface).set_position(-400, -300)
        view.get_viewport(s).set_destination(1000, 700)
        s.attach(dot.buffer, 0, 0)
        s.commit()
    c.sync()
    w.surface.damage(0, 0, 300, 200)
    w.surface.commit()
    time.sleep(0.05)
    took = max(wait() for _ in range(3))
    assert took < 2, f"{took:.1f} s behind many surfaces, one over the other"


def check_children(d):
    """Subsurfaces: where they are, which is above which, and that they go with their parent."""
    c = d.client()
    c.sub = c.bind("wl_subcompositor")
    w = Window(c, 300, 200, GREEN)
    x, y, _, _ = find(d.shot(), GREEN)
    kids = []
    for color, at in ((RED, (20, 20)), (BLUE, (60, 40))):
        s = c.wl_compositor.create_surface()
        sub = c.sub.get_subsurface(s, w.surface)
        sub.set_position(*at)
        s.attach(Picture(c, 80, 60, color).buffer, 0, 0)
        s.commit()
        kids.append((s, sub))
    w.surface.commit()
    c.sync()
    s = d.shot()
    same(find(s, RED)[:2], (x + 20, y + 20), "the first")
    same(s.at(x + 70, y + 50), (0, 0, 255), "the second is above")
    kids[0][1].place_above(kids[1][0])
    c.sync()
    same(d.shot().at(x + 70, y + 50), (255, 0, 0), "now the first")
    kids[0][1].place_below(w.surface)
    c.sync()
    same(find(d.shot(), RED), None, "below the window")
    p = c.wl_seat.get_pointer()
    d.move(x + 130, y + 90)
    c.sync()
    same(c.take(p, "enter")[-1][1:], [kids[1][0], 70.0, 50.0], "the pointer in a child")
    # A child that a viewport stretches further, with no new picture.
    view = c.bind("wp_viewporter").get_viewport(kids[1][0])
    for size in ((90, 70), (40, 30), (120, 100)):
        view.set_destination(*size)
        kids[1][0].commit()
        c.sync()
        d.move(3, 300)
        same(find(d.shot(), BLUE), (x + 60, y + 40, x + 59 + size[0], y + 39 + size[1]), f"stretched to {size}")
    w.top.set_minimized()
    c.sync()
    same(find(d.shot(), BLUE), None, "they go with it")


def check_scale(d):
    """A picture larger than its surface, by a scale and by a viewport, and one with an alpha."""
    c = d.client()
    w = Window(c, 300, 200, GREEN)
    x, y, _, _ = find(d.shot(), GREEN)
    big = Picture(c, 300, 200, RED, scale=2)
    w.surface.set_buffer_scale(2)
    w.surface.attach(big.buffer, 0, 0)
    w.surface.damage(0, 0, 300, 200)
    w.surface.commit()
    c.sync()
    same(find(d.shot(), RED)[:2], (x, y), "at twice the size")
    same(find(d.shot(), RED)[2], x + 299, "its width")
    view = c.bind("wp_viewporter").get_viewport(w.surface)
    view.set_destination(150, 100)
    w.surface.commit()
    c.sync()
    same(find(d.shot(), RED)[2], x + 149, "through a viewport")
    # Its right half, at its own size and at another.
    big.fill(0, 0, 300, 400, BLUE)
    w.surface.attach(big.buffer, 0, 0)
    w.surface.damage(0, 0, 300, 200)
    view.set_source(150, 0, 150, 200)
    view.set_destination(300, 200)
    w.surface.commit()
    c.sync()
    s = d.shot()
    same((find(s, BLUE), find(s, RED)[0], find(s, RED)[2]), (None, x, x + 299), "a part of it, stretched")
    view.set_source(0, 0, 150, 100)
    view.set_destination(150, 100)
    w.surface.commit()
    c.sync()
    s = d.shot()
    same((find(s, RED), find(s, BLUE)[2]), (None, x + 149), "another part")
    view.destroy()
    w.surface.set_buffer_scale(1)
    w.paint(300, 200, 0x80800000, form=0)
    dot = d.shot().at(x + 150, y + 100)
    assert 128 <= dot[0] < 250 and dot[1] < 250, dot


def check_paste(d):
    """What one program copies another pastes, its kinds first, and a program that goes takes it along."""
    a, b = d.client(), d.client()
    Window(a, 200, 100, GREEN)
    source = a.bind("wl_data_device_manager").create_data_source()
    source.offer("text/plain;charset=utf-8")
    source.offer("text/html")
    a.bind("wl_data_device_manager").get_data_device(a.wl_seat).set_selection(source, 1)
    a.sync()
    Window(b, 200, 100, RED)
    device = b.bind("wl_data_device_manager").get_data_device(b.wl_seat)
    b.sync()
    offer = b.take(device, "selection")[-1][0]
    same([o[0] for o in b.take(offer, "offer")], ["text/plain;charset=utf-8", "text/html"], "the kinds")
    r, w = os.pipe()
    offer.receive("text/html", w)
    os.close(w)
    b.sync(), a.sync()
    kind, fd = a.take(source, "send")[0]
    same(kind, "text/html", "what is asked for")
    os.write(fd, "Grüße".encode())
    os.close(fd)
    same(os.read(r, 100).decode(), "Grüße", "what is pasted")
    a.close()
    d.move(3, 300)
    b.sync()
    same(b.take(device, "selection")[-1], [None], "after it has gone")


def big(c, *sides):
    """Surfaces with pictures of 500 by so many dots, each in a file that takes no room."""
    for h in sides:
        s = c.wl_compositor.create_surface()
        f = os.memfd_create("big")
        os.ftruncate(f, 500 * 4 * 16000)
        pool = c.wl_shm.create_pool(f, 500 * 4 * 16000)
        while h > 0:
            s = c.wl_compositor.create_surface()
            s.attach(pool.create_buffer(0, 500, min(h, 16000), 2000, 1), 0, 0)
            s.damage(0, 0, 1, 1)
            s.commit()
            h -= 16000


def check_faults(d):
    """A program that breaks the rules is told and let go, and no other notices."""
    good = d.client()
    Window(good, 200, 100, GREEN)
    faults = {
        "no such object": lambda c: c.raw(99, 0, b""),
        "no such request": lambda c: c.raw(c.wl_compositor.number, 77, b""),
        "too short": lambda c: c.raw(c.wl_compositor.number, 0, b""),
        "a number in use": lambda c: c.raw(c.wl_compositor.number, 0, struct.pack("=I", 1)),
        "a buffer outside its pool": lambda c: c.wl_shm.create_pool(os.memfd_create("x"), 100).create_buffer(0, 50, 50, 200, 1),
        "a buffer before its pool": lambda c: c.wl_shm.create_pool(os.memfd_create("x"), 100).create_buffer(-4, 5, 5, 20, 1),
        "no file": lambda c: c.raw(c.wl_shm.number, 0, struct.pack("=Ii", c.next, 100)),
        "a length that is none": lambda c: c.sock.sendall(struct.pack("=II", 1, 4 << 16)),
        "a surface under itself": lambda c: (lambda s: c.bind("wl_subcompositor").get_subsurface(s, s))(
            c.wl_compositor.create_surface()),
        "more memory than there is": lambda c: big(c, 60000),
        "a region that ends nowhere": lambda c: (lambda r: [r.add(-1 << 31, -1 << 31, (1 << 31) - 1, (1 << 31) - 1), r.subtract(
            (1 << 31) - 1, -1 << 31, (1 << 31) - 1, 5), r.add(2 * 10**9, 0, 10, 10), r.subtract(-2 * 10**9, 0, 10, 10), c.raw(99, 0, b"")])(
            c.wl_compositor.create_region()),
        "a pointer's shape that is none": lambda c: c.bind("wp_cursor_shape_manager_v1").get_pointer(c.wl_seat.get_pointer()).set_shape(1, 1000),
        "a part of a picture that is none": lambda c: c.bind("wp_viewporter").get_viewport(c.wl_compositor.create_surface()).set_source(0, 0, 0, 5),
        "two roles": lambda c: (lambda s: [c.xdg_wm_base.get_xdg_surface(s) for _ in range(2)])(c.wl_compositor.create_surface()),
    }
    for what, act in faults.items():
        c = d.client()
        act(c)
        try:
            c.sync()
        except (ConnectionError, BrokenPipeError):
            pass
        else:
            raise AssertionError(f"{what}: it goes on")
        good.sync()
    # Thirty-two screens full are not too much, again and again.
    c = d.client()
    s = c.wl_compositor.create_surface()
    f = os.memfd_create("big")
    os.ftruncate(f, 1400 * 4 * 16000)
    pool = c.wl_shm.create_pool(f, 1400 * 4 * 16000)
    for w in (1400, 1300, 1400, 1300):
        s.attach(pool.create_buffer(0, w, 16000, 5600, 1), 0, 0)
        s.commit()
        c.sync()
    assert find(d.shot(), GREEN), "the good one's window"


def check_short(d):
    """A file of pixels that is shorter than was said, or grows shorter, stops nothing."""
    c = d.client()
    w = Window(c, 200, 100, GREEN)
    os.ftruncate(w.picture.fd, 4096)
    w.surface.attach(w.picture.buffer, 0, 0)
    w.surface.damage_buffer(0, 0, 200, 100)
    w.surface.commit()
    c.sync()
    fd = os.memfd_create("empty")
    w.surface.attach(c.wl_shm.create_pool(fd, 200 * 100 * 4).create_buffer(0, 200, 100, 800, 0), 0, 0)
    w.surface.commit()
    c.sync()
    d.shot()
    d.alive()


def check_gone(d):
    """A program that ends takes its windows and menus along, and the keys go to the next."""
    a, b = d.client(), d.client()
    Window(a, 300, 200, GREEN)
    k = a.wl_seat.get_keyboard()
    w = Window(b, 200, 100, RED)
    popup(b, w, 50, 50, (0, 0, 10, 10), 6, 8, 0, BLUE)
    a.sync()
    a.take(k, "enter")
    b.close()
    d.move(3, 300)
    s = d.shot()
    same((find(s, RED), find(s, BLUE)), (None, None), "what is left of it")
    a.sync()
    same(len(a.take(k, "enter")), 1, "the keys")


def check_leave(d):
    """Super+Shift+Q asks every window to close and leaves when the last has; asked for again, it leaves at once."""
    a, b = d.client(), d.client()
    one, two = Window(a, 300, 200, GREEN), Window(b, 200, 100, RED)
    d.key(125, 42, 16)
    a.sync(), b.sync()
    same((len(a.take(one.top, "close")), len(b.take(two.top, "close"))), (1, 1), "both are asked")
    b.close()
    d.shot()
    assert d.process.poll() is None and find(d.shot(), GREEN), "it waits for the other"
    d.control.sendall(b"key 125 1\nkey 42 1\nkey 16 1\n")
    same(d.process.wait(10), 0, "how it ended")


def check_launch(d):
    """The dock starts a program; the search finds one by its name and Enter starts it."""
    d.press(443, 650)
    d.key(125, 57)
    for n in (20, 18, 19):  # t e r
        d.key(n)
    d.key(28)
    for name in ("Files", "Terminal"):
        for _ in range(100):
            if (d.dir / f"started-{name}").exists():
                break
            time.sleep(0.05)
        else:
            raise AssertionError(f"{name} was not started")


def check_screen(d):
    """The screen changes its size, larger and smaller: windows stay on it and programs hear of it."""
    c = d.client()
    w = Window(c, 300, 200, GREEN)
    w.top.set_maximized()
    w.follow()
    for size in ((640, 480), (700, 500), (1200, 500), (1400, 900)):
        d.do("size %d %d" % size)
        c.sync()
        same(c.take(c.wl_output, "mode")[-1][1:3], list(size), "what programs hear")
        same(w.follow()[0], size[0], "a zoomed window's width")
        s = d.shot()
        same((s.w, s.h), size, "the picture's size")
        same(find(s, GREEN)[2], size[0] - 1, "the window on it")
        assert s.at(size[0] // 2, 10) != s.at(size[0] // 2, MENU + BAR + 5), "no menu bar"


def check_frames(d):
    """A callback comes for each commit that asks, with nothing new to draw too, and a hidden window's as well."""
    c = d.client()
    w = Window(c, 200, 100, GREEN)
    for hidden in (False, True):
        if hidden:
            w.top.set_minimized()
        for _ in range(3):
            done = w.surface.frame()
            w.surface.commit()
            start = time.time()
            while not c.take(done, "done"):
                assert time.time() - start < 5, "no callback"
                c.read()


def check_cursor(d):
    """The pointer's picture: a shape, a program's own, none; and never that of a program it is not on."""
    a, b = d.client(), d.client()
    w = Window(a, 300, 200, GREEN)
    p, other = a.wl_seat.get_pointer(), b.wl_seat.get_pointer()
    x, y, _, _ = find(d.shot(), GREEN)
    d.move(x + 100, y + 100)

    def around():
        s = d.shot()
        return {s.at(x + i, y + j) for i in range(80, 130) for j in range(80, 130)}
    assert len(around()) > 1, "no pointer"
    b.sync()
    other.set_cursor(1, None, 0, 0)
    b.sync()
    assert len(around()) > 1, "another program took it away"
    p.set_cursor(1, None, 0, 0)
    a.sync()
    same(around(), {(0, 255, 0)}, "a hidden pointer")
    s = a.wl_compositor.create_surface()
    s.attach(Picture(a, 8, 8, RED).buffer, 0, 0)
    s.commit()
    p.set_cursor(1, s, 4, 4)
    a.sync()
    same(find(d.shot(), RED), (x + 96, y + 96, x + 103, y + 103), "its own")
    a.bind("wp_cursor_shape_manager_v1").get_pointer(p).set_shape(1, 9)
    a.sync()
    same(find(d.shot(), RED), None, "a shape instead")
    assert w


def check_whole(d):
    """What is drawn bit by bit is what a picture drawn whole is: windows, menus and the pointer at random."""
    rng = random.Random(int(os.environ.get("NOISE", "7")))
    clients = [d.client() for _ in range(3)]
    windows = [Window(c, 200 + 60 * i, 140 + 30 * i, color, f"Window {i}", "files")
               for i, (c, color) in enumerate(zip(clients, (GREEN, RED, 0x80004000)))]
    for turn in range(12):
        for _ in range(6):
            w = rng.choice(windows)
            act = rng.randrange(9)
            x, y = rng.randrange(1000), rng.randrange(700)
            if act == 0:
                d.drag(x, y, rng.randrange(1000), rng.randrange(700))
            elif act == 1:
                d.press(x, y)
            elif act == 2:
                w.paint(rng.randrange(150, 500), rng.randrange(80, 400), form=0)
            elif act == 3:
                w.picture.fill(10, 10, 50, 40, rng.randrange(1 << 24) | 0xff000000)
                w.surface.attach(w.picture.buffer, 0, 0)
                w.surface.damage_buffer(10, 10, 50, 40)
                w.surface.commit()
            elif act == 4:
                d.press(24, 15)
            elif act == 5:
                w.top.set_title("Title %d" % rng.randrange(100))
            elif act == 6:
                d.key(125, 15)
            elif act == 7:
                d.key(1)
            else:
                w.follow()
            w.client.sync()
            d.move(x, y)
        bits = d.shot()
        d.do("redraw")
        whole = d.shot()
        if bits.dots != whole.dots:
            wrong = [(i // 3 % 1000, i // 3 // 1000) for i in range(0, len(bits.dots), 3) if bits.dots[i:i + 3] != whole.dots[i:i + 3]]
            raise AssertionError(f"turn {turn}: {len(wrong)} dots differ, from {wrong[0]} to {wrong[-1]}")


def check_noise(d):
    """Programs that say things at random, in the protocol's form and out of it."""
    rng = random.Random(int(os.environ.get("NOISE", "1")))
    good = d.client()
    Window(good, 200, 100, GREEN)
    for _ in range(int(os.environ.get("NOISE_CLIENTS", "150"))):
        c = d.client()
        w = Window(c, 60, 40, BLUE) if rng.random() < 0.5 else None
        for name in ("wl_subcompositor", "wl_data_device_manager", "wp_viewporter", "wp_cursor_shape_manager_v1"):
            c.bind(name)
        try:
            for _ in range(rng.randrange(1, 60)):
                body = b"".join(struct.pack("=I", rng.choice((0, 1, 2, 3, c.next, rng.randrange(40), rng.getrandbits(32), 1 << 31, 60, 40)))
                                for _ in range(rng.randrange(8)))
                files = [os.memfd_create("n")] if rng.random() < 0.1 else []
                c.raw(rng.randrange(c.next + 2), rng.randrange(14), body, files)
                for f in files:
                    os.close(f)
            c.sock.sendall(rng.randbytes(rng.randrange(40)))
        except (BrokenPipeError, ConnectionResetError):
            pass
        c.close()
        good.sync()
        assert w or True
    d.alive()
    assert find(d.shot(), GREEN), "the good one's window"


def run(program, fonts, checks, chosen, title):
    failed = 0
    for name in chosen or checks:
        started = time.time()
        with tempfile.TemporaryDirectory(prefix="cosmo-desktop-") as directory:
            d = None
            try:
                d = Desktop(os.path.abspath(program), os.path.abspath(fonts), directory)
                checks[name](d)
                d.end()
                print(f"  ok    {name} ({time.time() - started:.1f} s): {checks[name].__doc__.splitlines()[0]}", flush=True)
            except Exception:  # noqa: BLE001
                failed += 1
                for p in d.programs if d else []:
                    p.kill()
                    p.wait()
                print(f"  FAIL  {name}: {traceback.format_exc(limit=-3)}", flush=True)
                if d:
                    d.process.kill()
                    d.process.wait()
                    print("  it said: " + d.said()[-800:])
    print(f"{title}: {'FAIL' if failed else 'PASS'}: {len(chosen or checks) - failed} checks passed, {failed} failed")
    return 1 if failed else 0


def checks_of(names):
    return {n[6:]: f for n, f in names.items() if n.startswith("check_")}


if __name__ == "__main__":
    sys.exit(run(sys.argv[1], sys.argv[2], checks_of(globals()), sys.argv[3:], "desktop"))
