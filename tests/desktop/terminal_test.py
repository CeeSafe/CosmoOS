#!/usr/bin/env python3
"""The Terminal, on this computer: what a program's output makes of the screen, and its window on the desktop.

    terminal_test.py TERMINAL DESKTOP FONTS [CHECK...]

TERMINAL and DESKTOP are cosmo-terminal and cosmo-desktop built for this computer. The first checks give the Terminal a
program's output and read its cells (cosmo-terminal --cells); the others type and point at its window, where a program
of this test's (this file, as "shell") says what reaches it.
"""
import json
import os
import signal
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from desktop_test import LEFT, RIGHT, checks_of, run, same  # noqa: E402

TERMINAL = ""
CONTROL, SHIFT, ALT = 29, 42, 56
UP, DOWN, RIGHT_KEY, LEFT_KEY, PAGE_UP, PAGE_DOWN = 103, 108, 106, 105, 104, 109
# Where the first cell of the window is, and how large the cells are.
CELL_W, CELL_H = 9, 20


def cells(output, columns=10, rows=4):
    done = subprocess.run([TERMINAL, "--cells", str(columns), str(rows)], input=output, capture_output=True, timeout=20)
    assert done.returncode == 0, (output[-60:], done.returncode, done.stderr[-300:])
    lines = done.stdout.decode().split("\n")
    return lines[:rows], tuple(map(int, lines[rows].split()[1:])), {
        tuple(map(int, l.split()[:2])): tuple(int(v, 16) for v in l.split()[2:4]) + (int(l.split()[4]),) for l in lines[rows + 1:-1]}


def check_screen(d):
    """Text, moves, erasing, inserting, scrolling and margins leave the screen that xterm has."""
    for output, lines, cursor in (
        (b"one\r\ntwo", ["one", "two", "", ""], (3, 1)),
        (b"0123456789ab", ["0123456789", "ab", "", ""], (2, 1)),
        (b"0123456789", ["0123456789", "", "", ""], (9, 0)),              # it waits at the edge
        (b"0123456789\rx", ["x123456789", "", "", ""], (1, 0)),
        (b"0123456789\x1b[Bx", ["0123456789", "         x", "", ""], (9, 1)),  # a move ends the wait
        (b"\x1b[?7l0123456789abc", ["012345678c", "", "", ""], (9, 0)),
        (b"1\n2\n3\n4\n5", [" 2", "  3", "   4", "    5"], (5, 3)),
        (b"1\r\n2\r\n3\r\n4\x1b[H\x1bMx", ["x", "1", "2", "3"], (1, 0)),
        (b"\x1b[2;3r\x1b[1Ha\x1b[2Hb\x1b[3Hc\x1b[4Hd\x1b[3H\nx", ["a", "c", "x", "d"], (1, 2)),
        (b"\x1b[3;4r\x1bMx", ["x", "", "", ""], (1, 0)),                   # above the margins they don't hold
        (b"1\r\n2\r\n3\r\n4\x1b[2H\x1b[L", ["1", "", "2", "3"], (0, 1)),
        (b"1\r\n2\r\n3\r\n4\x1b[2H\x1b[2M", ["1", "4", "", ""], (0, 1)),
        (b"1\r\n2\r\n3\r\n4\x1b[2H\x1b[99M", ["1", "", "", ""], (0, 1)),
        (b"1\r\n2\r\n3\r\n4\x1b[2S", ["3", "4", "", ""], (1, 3)),
        (b"1\r\n2\r\n3\r\n4\x1b[T", ["", "1", "2", "3"], (1, 3)),
        (b"abcdef\x1b[3G\x1b[2@", ["ab  cdef", "", "", ""], (2, 0)),
        (b"abcdef\x1b[3G\x1b[2P", ["abef", "", "", ""], (2, 0)),
        (b"abcdef\x1b[3G\x1b[2X", ["ab  ef", "", "", ""], (2, 0)),
        (b"abcdef\x1b[3G\x1b[K", ["ab", "", "", ""], (2, 0)),
        (b"abcdef\x1b[3G\x1b[1K", ["   def", "", "", ""], (2, 0)),
        (b"1\r\n2\r\n3\x1b[2H\x1b[J", ["1", "", "", ""], (0, 1)),
        (b"1\r\n2\r\n3\x1b[2H\x1b[1J", ["", "", "3", ""], (0, 1)),
        (b"1\x1b[2J", ["", "", "", ""], (1, 0)),
        (b"a\tb", ["a       b", "", "", ""], (9, 0)),
        (b"\x1b[3;4H\x1b7\x1b[H\x1b8x", ["", "", "   x", ""], (4, 2)),
        (b"\x1b[99;99Hx", ["", "", "", "         x"], (9, 3)),
        (b"main\x1b[?1049h\x1b[Hother\x1b[?1049lx", ["mainx", "", "", ""], (5, 0)),
        (b"\x1b(0lqk\x1b(Bq", ["┌─┐q", "", "", ""], (4, 0)),
        (b"ab\x1b[3b", ["abbbb", "", "", ""], (5, 0)),
        ("漢字".encode(), ["漢字", "", "", ""], (4, 0)),
        ("012345678漢".encode(), ["012345678", "漢", "", ""], (2, 1)),       # half of one is no character
        ("漢\r\x1b[Cx".encode(), [" x", "", "", ""], (2, 0)),
        ("e\u0301x".encode(), ["e\u0301x", "", "", ""], (2, 0)),
        (b"a\xffb\xe6\xbcc", ["a\ufffdb\ufffdc", "", "", ""], (5, 0)),       # what is no UTF-8
        (b"\x1b]0;a title\x07x\x1b]2;another\x1b\\y\x1bPq#0\x1b\\z", ["xyz", "", "", ""], (3, 0)),
        (b"\x1b[999999999999;5Hx\x1b[;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;;m", ["", "", "", "    x"], (5, 3)),
        (b"ab\x1bcx", ["x", "", "", ""], (1, 0)),
        (b"\x1b7\x1b[3;4r\x1b[?6h\x1b8\x1b[6nx", ["x", "", "", ""], (1, 0)),   # asked where it is, above the margins it counts from
        ("a\u200db\u200bc\u2764\ufe0fx".encode(), ["abc\u2764x", "", "", ""], (5, 0)),  # what joins and parts is nothing to see
    ):
        got = cells(output)
        same((got[0], got[1]), (lines, cursor), output)


def check_colors(d):
    """Colours of 16, of 256 and of all, and the looks of text."""
    none = 0xffffffff
    for output, ink, paper, look in (
        (b"\x1b[31m", 0xf0607a, none, 0), (b"\x1b[42m", none, 0x5fd39a, 0), (b"\x1b[91m", 0xff8a9c, none, 0),
        (b"\x1b[38;5;196m", 0xff0000, none, 0), (b"\x1b[48;5;244m", none, 0x808080, 0), (b"\x1b[38;5;67m", 0x5f87af, none, 0),
        (b"\x1b[38;2;1;2;3m", 0x010203, none, 0), (b"\x1b[38:2::1:2:3m", 0x010203, none, 0), (b"\x1b[38:5:196m", 0xff0000, none, 0), (b"\x1b[4:3;31m", 0xf0607a, none, 8),
        (b"\x1b[1m", none, none, 1), (b"\x1b[1;22;4m", none, none, 8), (b"\x1b[4m\x1b[4:0m", none, none, 0), (b"\x1b[31;42;1;7m\x1b[4m\x1b[m\x1b[32m", 0x5fd39a, none, 0),
    ):
        got = cells(output + b"x")[2].get((0, 0), (none, none, 0))
        same(got, (ink, paper, look), output)


def shell(d, **more):
    """The Terminal with this test's program in it, once that has said how large its screen is."""
    path = d.dir / "shell"
    path.write_text(f"#!{sys.executable}\nimport runpy, sys\nsys.argv = ['shell', {str(d.dir / 'heard')!r}]\n"
                    f"runpy.run_path({os.path.abspath(__file__)!r}, run_name='shell')\n")
    path.chmod(0o755)
    p = d.start(TERMINAL, SHELL=str(path), **more)
    wait(lambda: heard(d)["sizes"], "the program's start")
    d.shot()
    return p


def heard(d):
    """What reached the program: its sizes, and all bytes."""
    lines = (d.dir / "heard").read_text().split("\n")[:-1] if (d.dir / "heard").exists() else []
    said = [json.loads(line) for line in lines]
    return {"sizes": [s["size"] for s in said if "size" in s], "bytes": b"".join(bytes(s["bytes"]) for s in said if "bytes" in s),
            "end": [s["end"] for s in said if "end" in s]}


def wait(what, name, seconds=10):
    end = time.time() + seconds
    while time.time() < end:
        if (got := what()):
            return got
        time.sleep(0.02)
    raise AssertionError(f"{name}: not after {seconds} seconds")


def expect(d, want, name):
    """The program hears exactly this next."""
    before = getattr(d, "read", 0)
    try:
        wait(lambda: len(heard(d)["bytes"]) - before >= len(want), name, 5)
    except AssertionError:
        pass
    got = heard(d)["bytes"][before:]
    d.read = before + len(got)
    same(got, want, name)


def tell(d, output):
    """Has the program write this, and waits until it is on the screen."""
    d.count = getattr(d, "count", 0) + 1
    (d.dir / f"say{d.count}").write_bytes(output)
    wait(lambda: not (d.dir / f"say{d.count}").exists(), "the program's writing")
    time.sleep(0.15)


def cell(column, row):
    """A place in the middle of a cell of the window that a desktop of 1000 by 700 gives the Terminal."""
    return 122 + column * CELL_W + 4, 93 + row * CELL_H + 10


def check_keys(d):
    """Each key sends what xterm's does."""
    shell(d)
    for keys, want in (
        ([30], b"a"), ([SHIFT, 30], b"A"), ([CONTROL, 46], b"\x03"), ([CONTROL, 26], b"\x1b"), ([CONTROL, 57], b"\0"),
        ([ALT, 33], b"\x1bf"), ([28], b"\r"), ([14], b"\x7f"), ([15], b"\t"), ([SHIFT, 15], b"\x1b[Z"), ([1], b"\x1b"),
        ([UP], b"\x1b[A"), ([DOWN], b"\x1b[B"), ([RIGHT_KEY], b"\x1b[C"), ([LEFT_KEY], b"\x1b[D"), ([CONTROL, RIGHT_KEY], b"\x1b[1;5C"),
        ([102], b"\x1b[H"), ([107], b"\x1b[F"), ([110], b"\x1b[2~"), ([111], b"\x1b[3~"), ([PAGE_UP], b"\x1b[5~"),
        ([PAGE_DOWN], b"\x1b[6~"), ([59], b"\x1bOP"), ([62], b"\x1bOS"), ([63], b"\x1b[15~"), ([88], b"\x1b[24~"),
        ([CONTROL, SHIFT, 12], b"\x1f"), ([CONTROL, 53], b"\x1f"), ([CONTROL, SHIFT, 3], b"\0"), ([CONTROL, 9], b"\x7f"),
        ([SHIFT, 63], b"\x1b[15;2~"), ([SHIFT, 59], b"\x1b[1;2P"),
    ):
        d.key(*keys)
        expect(d, want, keys)
    tell(d, b"\x1b[?1h")
    d.key(UP)
    expect(d, b"\x1bOA", "an arrow in the application's mode")
    tell(d, b"\x1b[6n\x1b[c")
    expect(d, b"\x1b[1;1R\x1b[?62;22c", "what it answers")
    (d.dir / "choices").write_text("keys=de\n")
    time.sleep(1.5)
    d.key(CONTROL, 100, 9)
    expect(d, b"\x1b", "Control with a German [, which is AltGr and 8")


def check_size(d):
    """The program is told its size, and a window that changes keeps the text, broken where it is now narrower."""
    shell(d)
    same(heard(d)["sizes"][0], [84, 24, 772, 496], "at the start")
    tell(d, b"\r\n".join(b"%02d " % i + b"abcdefghij" * 7 for i in range(24)))
    d.drag(888, 583, 488, 583)
    size = wait(lambda: [z for z in heard(d)["sizes"] if 35 <= z[0] <= 45], "the new size")[-1]
    same(size[1], 24, "the lines")
    d.key(125, 33)  # Super+F: the whole screen, and back
    wait(lambda: heard(d)["sizes"][-1][0] > 100, "the whole screen's size")
    assert d.process.poll() is None


def check_copy(d):
    """Text that the pointer goes over is copied, without the spaces at the end of its lines, and pasted."""
    shell(d)
    tell(d, b"first line\r\nsecond\r\n" + "漢字 end".encode())
    d.do("move %d %d" % cell(6, 0), f"button {LEFT} 1", "move %d %d" % cell(3, 1), "move %d %d" % cell(4, 2), f"button {LEFT} 0")
    time.sleep(0.1)
    d.key(CONTROL, SHIFT, 46)
    c = d.client()
    device = c.bind("wl_data_device_manager").get_data_device(c.wl_seat)
    c.sync()
    d.key(CONTROL, SHIFT, 47)
    expect(d, "line\rsecond\r漢字".encode(), "pasted")
    tell(d, b"\x1b[?2004h")
    d.key(CONTROL, SHIFT, 47)
    expect(d, "\x1b[200~line\rsecond\r漢字\x1b[201~".encode(), "pasted for a program that asks")
    assert device
    # The nearest edge between two letters counts, and a line's last place has one too.
    tell(d, b"\x1b[?2004l\x1b[H\x1b[J" + b"0123456789" * 9)
    x, y = cell(83, 0)
    d.drag(cell(80, 0)[0] + 3, y, x + 4, y)
    d.key(CONTROL, SHIFT, 46)
    d.key(CONTROL, SHIFT, 47)
    expect(d, b"123", "from one edge to the last")


def check_scroll(d):
    """The wheel and Shift+PageUp look back, and typing comes to the end again."""
    shell(d)
    tell(d, b"\x1b[41m\x1b[K top\x1b[m" + b"\r\n" * 40)
    red = lambda: d.shot().at(*cell(40, 0)) == (0xf0, 0x60, 0x7a)  # noqa: E731
    assert not red(), "before"
    d.do("move %d %d" % cell(5, 5), "wheel -200")
    time.sleep(0.15)
    assert red(), "the wheel"
    d.type("x")
    time.sleep(0.15)
    assert not red(), "after a key"
    for _ in range(2):
        d.key(SHIFT, PAGE_UP)
    time.sleep(0.15)
    assert red(), "Shift+PageUp"


def check_mouse(d):
    """A program that asks for the mouse is told of it."""
    shell(d)
    tell(d, b"\x1b[?1000h\x1b[?1006h")
    d.press(*cell(4, 2))
    expect(d, b"\x1b[<0;5;3M\x1b[<0;5;3m", "a press")
    d.do("wheel -2", "wheel 1")
    expect(d, b"\x1b[<64;5;3M" * 2 + b"\x1b[<65;5;3M", "the wheel, notch by notch")
    d.press(*cell(5, 2), button=RIGHT)
    d.press(*cell(5, 2), button=274)
    expect(d, b"\x1b[<2;6;3M\x1b[<2;6;3m\x1b[<1;6;3M\x1b[<1;6;3m", "the other two buttons")
    d.do(f"key {CONTROL} 1")
    d.press(*cell(5, 2))
    d.do(f"key {CONTROL} 0")
    expect(d, b"\x1b[<16;6;3M\x1b[<16;6;3m", "with Control")
    tell(d, b"\x1b[?1002h")
    d.move(*cell(1, 1))
    d.do("move %d %d" % cell(2, 1), f"button {LEFT} 1", "move %d %d" % cell(3, 1), "move %d %d" % cell(3, 2), f"button {LEFT} 0",
         "move %d %d" % cell(7, 2))
    expect(d, b"\x1b[<0;3;2M\x1b[<32;4;2M\x1b[<32;4;3M\x1b[<0;4;3m", "a drag")
    tell(d, b"\x1b[?1003h")
    d.do("move %d %d" % cell(8, 2))
    expect(d, b"\x1b[<35;9;3M", "a move with no button")
    # With Shift it is the person's: the text is chosen.
    tell(d, b"\x1b[H\x1b[Jabcdef")
    d.do(f"key {SHIFT} 1")
    d.drag(cell(1, 0)[0] - 4, cell(1, 0)[1], cell(4, 0)[0] - 4, cell(4, 0)[1])
    d.do(f"key {SHIFT} 0")
    time.sleep(0.1)
    d.key(CONTROL, SHIFT, 46)
    d.read = len(heard(d)["bytes"])
    d.key(CONTROL, SHIFT, 47)
    expect(d, b"bcd", "what was chosen with Shift")
    tell(d, b"\x1b[?1000h\x1b[?1006l")
    d.press(*cell(4, 2))
    expect(d, b"\x1b[M %#\x1b[M#%#", "a press, the old way")


def check_letters(d):
    """An accent of its own is drawn on its letter, a mark that no font has leaves the letter, and the cursor covers all of a wide one."""
    shell(d)

    def look(column, width=1):
        s = d.shot()
        x, y = cell(column, 0)
        return [s.at(i, j) for j in range(y - 10, y + 10) for i in range(x - 4, x - 4 + width * CELL_W)]
    tell(d, "\x1b[?25leéée\u0301e\u0591".encode())
    plain, whole, marked, odd = look(0), look(2), look(3), look(4)
    assert whole != plain, "é is e"
    apart = sum(a != b for a, b in zip(whole, marked))
    assert apart < 12, f"e with an accent is not é: {apart} dots differ"
    same(odd, plain, "a letter with a mark that no font has")
    paper = look(20)[0]
    tell(d, "\x1b[H\x1b[J漢".encode())
    wide = look(1)
    assert any(dot != paper for dot in wide), "nothing in its right half"
    tell(d, b"\x1b[?25h\r")
    half = look(1)
    assert half[0] == (0x4f, 0xd1, 0xc5) and len(set(half)) > 1, "its right half under the cursor"
    tell(d, b"\x1b[2C")
    same(look(1), wide, "after the cursor has gone")


def check_title(d):
    """A title of any length is the window's, as far as a message has room."""
    p = shell(d)
    for n in (4000, 4079, 4080, 4084, 4090):
        tell(d, b"\x1b]0;" + "ä".encode() * (n // 2) + b"\x07")
        assert p.poll() is None, f"the Terminal ended with a title of {n} bytes"
    d.type("x")
    expect(d, b"x", "a key afterwards")


def check_mute(d):
    """A program that asks without end and does not read: the Terminal keeps only so many answers for it, and Control C still ends it."""
    signal.signal(signal.SIGINT, signal.SIG_IGN)  # as in what a script starts beside itself; the shell must not have it so
    p = d.start(TERMINAL, "--run", "sh", "-c", "stty -echo; exec yes \"$(printf '\\033[c\\033[6n\\033[c')\"")
    memory = lambda: int(Path(f"/proc/{p.pid}/statm").read_text().split()[1]) * 4 // 1024  # noqa: E731
    signal.signal(signal.SIGINT, signal.default_int_handler)
    time.sleep(1)
    before = memory()
    time.sleep(3)
    assert memory() < before + 8, f"{memory()} MiB, and {before} three seconds before"
    d.key(CONTROL, 46)
    same(p.wait(10), 0, "the Terminal after Control C")


def ticks(p):
    return sum(map(int, Path(f"/proc/{p.pid}/stat").read_text().rsplit(")", 1)[1].split()[11:13]))


def check_flood(d):
    """A program that writes without end does not keep the window from the person."""
    shell(d)
    (d.dir / "flood").write_text("")
    time.sleep(0.5)
    started = time.time()
    d.type("q")
    expect(d, b"q", "a key in between")
    assert time.time() - started < 2, time.time() - started
    os.remove(d.dir / "flood")


def check_end(d):
    """The window goes with its program, and the program with its window."""
    p = shell(d)
    (d.dir / "leave").write_text("")
    same(p.wait(5), 0, "the Terminal, when its program has ended")
    os.remove(d.dir / "leave")
    os.remove(d.dir / "heard")
    p = shell(d)
    d.key(125, 17)  # Super+W
    same(p.wait(5), 0, "the Terminal, when it is closed")
    same(wait(lambda: heard(d)["end"], "the program's end"), ["hangup"], "why the program ended")
    # The shell's end is the window's, also when something that the shell started still has the terminal.
    p = d.start(TERMINAL, "--run", "sh", "-c", "trap '' HUP; sleep 9 & exit 0")
    same(p.wait(5), 0, "the Terminal, when its shell has left something behind")
    # A program that has given its terminal up costs nothing to wait for, and may take it again.
    p = d.start(TERMINAL, "--run", "sh", "-c", "exec 3>&0 4<&0; T=$(tty); exec 0</dev/null 1>/dev/null 2>&1 3>&- 4>&-; sleep 2; "
                "exec 1>$T; printf '\\033]0;back\\007'; sleep 1; exec sleep 1 1>/dev/null")
    time.sleep(0.6)
    before = ticks(p)
    time.sleep(1)
    assert ticks(p) - before < 20, f"{ticks(p) - before} hundredths of a second of work in one"
    same(p.wait(10), 0, "when it ends")


def program(heard_path):
    """The program in the Terminal: says what reaches it, and writes what it is told."""
    import fcntl
    import select
    import struct
    import termios
    import tty
    directory = Path(heard_path).parent
    out = open(heard_path, "a", buffering=1)
    say = lambda **what: out.write(json.dumps(what) + "\n")  # noqa: E731

    def size(*_):
        rows, columns, width, height = struct.unpack("4H", fcntl.ioctl(0, termios.TIOCGWINSZ, bytes(8)))
        say(size=[columns, rows, width, height])

    def hangup(*_):
        say(end="hangup")
        os._exit(0)

    signal.signal(signal.SIGWINCH, size)
    signal.signal(signal.SIGHUP, hangup)
    tty.setraw(0)
    size()
    count = 1
    while not (directory / "leave").exists():
        if select.select([0], [], [], 0.01)[0]:
            came = os.read(0, 4096)
            if not came:
                hangup()
            say(bytes=list(came))
        if (directory / "flood").exists():
            os.write(1, b"0123456789 abcdefghij\r\n" * 200)
        if (path := directory / f"say{count}").exists() and path.stat().st_size:
            os.write(1, path.read_bytes())
            path.unlink()
            count += 1


if __name__ == "shell":
    program(sys.argv[1])
elif __name__ == "__main__":
    TERMINAL = os.path.abspath(sys.argv[1])
    sys.exit(run(sys.argv[2], sys.argv[3], checks_of(globals()), sys.argv[4:], "terminal"))
