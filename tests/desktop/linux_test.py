#!/usr/bin/env python3
"""A Linux program's window, on this computer where that is Linux.

    linux_test.py LXWIN DESKTOP FONTS [CHECK...]

LXWIN is tests/linux/lxwin.c built. In CosmoOS tests/boot/desktop_test.py starts it from the launcher.
"""
import os
import shlex
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from desktop_test import checks_of, run, same  # noqa: E402
from files_test import wait  # noqa: E402

LXWIN = ""
RUN = Path(__file__).resolve().parents[2] / "ports" / "desktop" / "linux-run"
C, V, Q, SUPER, SPACE = 46, 47, 16, 125, 57


def late(d):
    """Another socket of the desktop's, where what a program says arrives a fifth of a second later, as on a computer that
    does something else in between. What the test does meanwhile is what it does too early."""
    here = socket.socket(socket.AF_UNIX)
    here.bind(f"{d.dir}/late")
    here.listen(1)

    def pass_on(a, b, delay):
        try:
            while True:
                data, files, _, _ = socket.recv_fds(a, 4096, 8)
                time.sleep(delay)
                if not data:
                    break
                sent = socket.send_fds(b, [data], files)
                b.sendall(data[sent:])
                for f in files:
                    os.close(f)
        except OSError:   # it ended with something unread
            pass
        for end in (a, b):
            try:
                end.shutdown(socket.SHUT_RDWR)
            except OSError:   # it has gone
                pass

    def serve():
        program, _ = here.accept()
        desktop = socket.socket(socket.AF_UNIX)
        desktop.connect(d.path)
        threading.Thread(target=pass_on, args=(desktop, program, 0), daemon=True).start()
        pass_on(program, desktop, 0.2)

    threading.Thread(target=serve, daemon=True).start()
    return "late"


def check_window(d):
    """It opens, hears the keys, and copies and pastes with the others."""
    first = d.start(LXWIN, WAYLAND_DISPLAY=os.path.basename(d.path))
    wait(lambda: d.shot().at(450, 250) == (0, 0xc0, 0x4f), "its window")
    d.key(C)
    said = d.dir / "program0"
    wait(lambda: "copied" in said.read_text(), "what it copied")
    second = d.start(LXWIN, WAYLAND_DISPLAY=late(d))
    # "shown" is what it has asked for. The desktop shows it, and gives it the keys, when it has heard that.
    wait(lambda: "lxwin: keys" in (d.dir / "program1").read_text(), "another, with the keyboard")
    d.key(V)
    wait(lambda: "pasted from a Linux program" in (d.dir / "program1").read_text(), "the first one's words")
    d.key(Q)
    wait(lambda: second.poll() is not None, "the end of the second")
    wait(lambda: said.read_text().count("lxwin: keys") == 2, "the keyboard, back at the first")
    d.key(Q)
    wait(lambda: first.poll() is not None, "the end of the first")
    assert (first.returncode, second.returncode) == (0, 0), (said.read_text(), first.returncode, second.returncode)


def check_launcher(d):
    """A program that is installed for this person while the desktop runs is in the launcher when that is opened next."""
    d.key(SUPER, SPACE)
    d.type("ne")
    d.key(1)
    own = d.dir / ".local/share/applications"
    own.mkdir(parents=True)
    (own / "new.desktop").write_text(f"[Desktop Entry]\nName=Newcomer\nExec=touch {d.dir}/ran\n")
    d.key(SUPER, SPACE)
    d.type("newc\n")
    wait(lambda: (d.dir / "ran").exists(), "the new program")
    # The person's own file of a name counts, not the machine's: here Settings', whose name nothing else has.
    (own / "settings.desktop").write_text(f"[Desktop Entry]\nName=Settings\nExec=touch {d.dir}/mine\n")
    d.key(SUPER, SPACE)
    d.type("setti\n")
    wait(lambda: (d.dir / "mine").exists(), "the person's own Settings")
    # One that is changed where it is, which its directory doesn't show.
    (own / "settings.desktop").write_text(f"[Desktop Entry]\nName=Settings\nExec=touch {d.dir}/other\n")
    d.key(SUPER, SPACE)
    d.type("setti\n")
    wait(lambda: (d.dir / "other").exists(), "the changed one")


def check_menu(d):
    """linux-run offers the programs of a folder in the launcher, those with a window, and forgets those that have gone."""
    root = d.dir / "root"
    entries = {
        "one": "[Desktop Entry]\nType=Application\nName=One's\nName[de]=Eins\nExec=lxwin --new %U\n[Desktop Action x]\nExec=no\nName=No\n",
        "two": "[Desktop Entry]\nName=Two\nExec=two\nStartupWMClass=Zwei\n",
        "top": "[Desktop Entry]\nName=Top\nExec=top\nTerminal=true\n",
        "odd": "[Desktop Entry]\nName=Odd\nExec=sh -c \"it's $HOME; id\" %f\n",
        "hid": "[Desktop Entry]\nName=Hid\nExec=hid\nNoDisplay=true\n",
    }
    (root / "usr/share/applications").mkdir(parents=True)
    for name, text in entries.items():
        (root / "usr/share/applications" / f"{name}.desktop").write_text(text)
    menu = d.dir / ".local/share/applications"
    menu.mkdir(parents=True)
    (menu / "mine.desktop").write_text("[Desktop Entry]\nName=Mine\nExec=mine\n")

    def offered(place=root):
        p = subprocess.run(["sh", str(RUN), "--menu", str(place)], env={"PATH": os.environ["PATH"], "HOME": str(d.dir)},
                           capture_output=True, text=True)
        assert p.returncode == 0, p.stderr
        return p.stdout, sorted(f.name for f in menu.iterdir())

    def named(place, *names):
        return [f"linux{str(place).replace('/', ',')},{name}.desktop" for name in names]

    odd, one, two = named(root, "odd", "one", "two")
    same(offered(), (f"3 programs of {root} are in the launcher.\n", [odd, one, two, "mine.desktop"]), "at first")
    same((menu / one).read_text(), "[Desktop Entry]\nType=Application\nName=One's\n"
         f"Exec=linux-run {root} lxwin --new\nStartupWMClass=one\nX-Linux-Root={root}\n", "one of them")
    # What a shell would read reaches one in the folder, not the launcher's.
    line = next(x for x in (menu / odd).read_text().split("\n") if x.startswith("Exec="))
    same(shlex.split(line[5:]), ["linux-run", str(root), "/bin/sh", "-c", "exec sh -c \"it's $HOME; id\""], "the odd one")
    same("StartupWMClass=Zwei" in (menu / two).read_text(), True, "its own name")
    # Another folder with a program of the same name: each keeps its own.
    other = d.dir / "other"
    (other / "usr/share/applications").mkdir(parents=True)
    (other / "usr/share/applications/one.desktop").write_text(entries["one"])
    same(offered(other)[1], sorted([odd, one, two, "mine.desktop", *named(other, "one")]), "with another folder's")
    (other / "usr/share/applications/one.desktop").unlink()
    offered(other)
    (root / "usr/share/applications/two.desktop").unlink()
    same(offered()[1], [odd, one, "mine.desktop"], "after one has gone")
    odd_place = d.dir / "a(24)"
    odd_place.mkdir()
    assert subprocess.run(["sh", str(RUN), "--menu", str(odd_place)], capture_output=True).returncode == 1
    for wrong in (["/"], ["/no/such/folder"], [], ["--menu"], ["--other", str(root)]):
        assert subprocess.run(["sh", str(RUN), *wrong], capture_output=True).returncode != 0, wrong


if __name__ == "__main__":
    LXWIN = os.path.abspath(sys.argv[1])
    sys.exit(run(sys.argv[2], sys.argv[3], checks_of(globals()), sys.argv[4:], "linux"))
