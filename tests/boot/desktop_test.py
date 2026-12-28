#!/usr/bin/env python3
"""desktop_test.py - the desktop in CosmoOS itself, on a virtio-gpu screen with a tablet and a keyboard (make
test-desktop; docs/desktop/testing.md).

The live image boots, and `pkg install desktop` brings the package (ports/desktop/) from a repository that this test
serves. Then, by what QEMU's screen shows and by what the serial console says of the system:

  a. `cosmo-desktop`, started on the console, draws its menu bar, its dock and what is behind them;
  b. a press on the dock opens the Terminal, whose window comes up, and a command that is typed into it runs;
  c. Settings opens from the search (Super+Space), and the colours chosen there are kept in the person's file and seen;
  d. Files opens from the dock;
  e. Super+W closes the window that is in front, and its program ends;
  f. the desktop ends (Super+Shift+Q) once its windows have closed, the console's text is back on the screen, and no program of the desktop's is left.

It reports how long the desktop took to its first picture and its memory; neither is a limit.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import install_test  # noqa: E402
import tlstest  # noqa: E402
from display_test import cell_scale, load_face, mouse, press, qmp, read_ppm, screen_until  # noqa: E402
from install_test import Boot, Fail, need  # noqa: E402
from ports_test import publish  # noqa: E402

ROSE = (0xf0, 0x60, 0x7a)   # the button that closes the window in front (desktop/session/src/shell.cee)
PICTURE = 48                # the side of a picture in the dock
T0 = time.monotonic()


class Screen:
    """What the display shows, and the hands on the machine."""

    def __init__(self, sock, shot, w, h):
        self.sock, self.shot, self.w, self.h = sock, shot, w, h

    def look(self):
        qmp(self.sock, "screendump", {"filename": self.shot, "device": "gpu0"})
        w, h, self.dots = read_ppm(self.shot)
        if (w, h) != (self.w, self.h):
            raise Fail(f"the screen is {w}x{h}, not {self.w}x{self.h}")
        return self

    def at(self, x, y):
        i = (y * self.w + x) * 3
        return tuple(self.dots[i:i + 3])

    def until(self, holds, what, budget=60.0):
        """Looks until `holds(self)` gives something, which it returns."""
        end = time.monotonic() + budget
        while True:
            got = holds(self.look())
            if got:
                return got
            if time.monotonic() > end:
                raise Fail(f"{what}: not on the screen after {budget:.0f} s ({self.shot})")
            time.sleep(0.25)

    def click(self, x, y):
        for events in ([{"type": "abs", "data": {"axis": a, "value": v * 0x7fff // (side - 1) + 1}} for a, v, side in
                        (("x", x, self.w), ("y", y, self.h))],
                       [{"type": "btn", "data": {"button": "left", "down": True}}],
                       [{"type": "btn", "data": {"button": "left", "down": False}}]):
            qmp(self.sock, "input-send-event", {"events": events})
            time.sleep(0.15)

    def keys(self, *names):
        """Keys held together."""
        qmp(self.sock, "send-key", {"keys": [{"type": "qcode", "data": n} for n in names], "hold-time": 80})
        time.sleep(0.25)

    def front(self):
        """The place of the front window's closing button; None with no window."""
        at = self.dots.find(bytes(ROSE) * 6)
        while at >= 0 and at % 3:
            at = self.dots.find(bytes(ROSE) * 6, at + 1)
        return None if at < 0 else (at // 3 % self.w, at // 3 // self.w)

    def dock(self):
        """The middles of the pictures in the dock, from left to right."""
        y = self.h - 10 - 10 - 4   # near their lower edge, where nothing is drawn on them
        ground = self.at(self.w // 2, self.h - 14)
        found, start = [], None
        for x in range(self.w):
            lit = max(abs(a - b) for a, b in zip(self.at(x, y), ground)) > 40 and abs(x - self.w // 2) < 300
            if lit and start is None:
                start = x
            elif not lit and start is not None:
                if PICTURE - 24 <= x - start <= PICTURE + 4:
                    found.append(((start + x) // 2, self.h - 45))
                start = None
        return found


def typed(text):
    names = {" ": "spc", "/": "slash", ".": "dot", "-": "minus", "\n": "ret", ">": "shift-dot"}
    return [names.get(c, c) for c in text]


PROGRAMS = ("cosmo-desktop", "cosmo-files", "cosmo-settings", "cosmo-terminal")


def programs(b, tag):
    """The desktop's programs that run: name -> pid. (The console's own shell has no loops.)"""
    out = b.run("sh -c 'for p in %s; do echo %s $p $(pidof $p); done'" % (" ".join(PROGRAMS), tag))
    said = [line.split() for line in out.splitlines() if line.startswith(f"{tag} cosmo-")]
    if [w[1] for w in said] != list(PROGRAMS) or any(len(w) > 3 for w in said):
        raise Fail(f"the desktop's programs could not be listed: {out[-600:]!r}")
    return {w[1]: int(w[2]) for w in said if len(w) == 3}


def check(args, results):
    work = args.workdir
    www = os.path.join(work, "www")
    os.makedirs(www)
    publish(www, args.repo, args.sign_key, 1)
    shutil.copy(args.lxwin, os.path.join(www, "lxwin"))
    server = tlstest.Server(www)
    w, h = (int(v) for v in args.size.split("x"))
    sock, shot = os.path.join(work, "qmp"), os.path.join(work, "screen.ppm")
    env = {"QEMU_DISPLAY": "virtio", "QEMU_GPU_SIZE": args.size, "QEMU_QMP": sock,
           "QEMU_EXTRA": (os.environ.get("QEMU_EXTRA", "") + mouse()).strip()}
    b = Boot("desktop", args.image, work, env, args.timeout)
    s = Screen(sock, shot, w, h)
    try:
        b.wait_prompt("the first prompt")
        b.per_command(240)
        out = b.status(f"echo 'desktop http://10.0.2.2:{server.port}/ports insecure' > /etc/pkg/repos.conf && "
                       "pkg update && pkg install desktop", "inst")
        need(out, r"^inst=0$", "pkg update && pkg install desktop")
        files = need(out, r"^pkg: installing desktop-\S+ \((\d+) files?\)$", "the package installed").group(1)

        # a. The first picture. The console goes on taking commands while the desktop has the screen.
        began = time.monotonic()
        b.run("cosmo-desktop > /tmp/desktop.log 2>&1 &")
        icons = s.until(lambda s: len(s.dock()) >= 4 and s.dock(), "the dock with its four pictures", 90.0)
        took = time.monotonic() - began
        if s.at(4, 4) == s.at(4, 60) or s.at(4, 60) == s.at(4, h // 2):
            raise Fail(f"no menu bar over the picture behind it: {s.at(4, 4)}, {s.at(4, 60)}, {s.at(4, h // 2)}")
        results.append(f"a. pkg install desktop ({files} files); its first picture {took:.1f} s after the command, on a {args.size} screen")

        # b. The Terminal, third in the dock after Files and Settings.
        s.click(*icons[2])
        terminal = s.until(lambda s: s.front(), "the Terminal's window")
        time.sleep(1.5)   # its shell's prompt
        press(sock, *typed("echo from-the-terminal > /tmp/typed\n"))
        for _ in range(40):
            out = b.run("cat /tmp/typed 2>/dev/null")
            if "from-the-terminal" in out:
                break
            time.sleep(0.5)
        need(out, r"^from-the-terminal$", "what the command typed into the Terminal wrote")
        running = programs(b, "one")
        if set(running) != {"cosmo-desktop", "cosmo-terminal"}:
            raise Fail(f"the desktop's programs that run: {running}")
        results.append("b. a press on the dock opened the Terminal, and the command typed into it ran")

        # c. Settings, by its name; then Dark, which is second of three at the top right of its first page.
        light = s.look().at(4, 4)
        s.keys("meta_l", "spc")
        time.sleep(0.5)
        press(sock, *typed("settings\n"))
        x, y = s.until(lambda s: s.front() not in (None, terminal) and s.front(), "Settings' window")
        time.sleep(1.0)
        for dx in range(500, 545, 15):
            s.click(x - 14 + dx, y - 14 + 134)
            if "look=dark" in b.run("sh -c 'cat ~/.config/cosmo/desktop.conf 2>/dev/null'"):
                break
        out = b.run("sh -c 'cat ~/.config/cosmo/desktop.conf; ls -la ~/.config /root'")
        need(out, r"^look=dark$", "the colours that were chosen, in the person's file")
        dark = s.until(lambda s: s.at(4, 4) != light and s.at(4, 4), "a dark menu bar")
        results.append("c. Super+Space, a name and Enter opened Settings; Dark was kept in ~/.config/cosmo/desktop.conf, and is seen")

        # d. Files.
        s.click(*icons[0])
        s.until(lambda s: s.front() not in (None, (x, y)), "Files' window")
        running = programs(b, "two")
        if set(running) != {"cosmo-desktop", "cosmo-terminal", "cosmo-files", "cosmo-settings"}:
            raise Fail(f"the desktop's programs that run: {running}")
        out = b.run("grep -H VmRSS " + " ".join(f"/proc/{p}/status" for p in running.values()))
        memory = {n: int(need(out, rf"/proc/{p}/status:VmRSS:\s+(\d+) kB", f"{n}'s memory").group(1)) // 1024 for n, p in running.items()}
        results.append("d. Files opened from the dock; resident memory, MiB: " + ", ".join(f"{n} {m}" for n, m in sorted(memory.items())))

        # e. The one in front goes.
        s.keys("meta_l", "w")
        s.until(lambda s: s.front() == (x, y), "Settings in front again after Super+W", 20.0)
        if "cosmo-files" in programs(b, "three"):
            raise Fail("Files runs on after its window was closed")
        results.append("e. Super+W closed Files, and its program ended")

        # f. A Linux program (tests/linux/lxwin.c) from a folder that stands for a distribution, by linux-run and the launcher.
        out = b.status("mkdir -p /srv/small/bin /srv/small/usr/share/applications && "
                       f"wget -q -O /srv/small/bin/lxwin http://10.0.2.2:{server.port}/lxwin && chmod 755 /srv/small/bin/lxwin && "
                       "printf '[Desktop Entry]\\nName=Linux Window\\nExec=/bin/lxwin %%U\\n' > /srv/small/usr/share/applications/lxwin.desktop && "
                       "sh -c 'linux-run --menu /srv/small'", "menu")
        need(out, r"^menu=0$", "linux-run --menu")
        need(out, r"^1 programs of /srv/small are in the launcher\.$", "the program in the launcher")
        s.keys("meta_l", "spc")
        time.sleep(0.5)
        press(sock, *typed("linux\n"))
        green = s.until(lambda s: s.dots.find(bytes((0, 0xc0, 0x4f)) * 40) >= 0, "the Linux program's window", 40.0)
        if not green:
            raise Fail("no green window")
        # It copies its words, and the Terminal, which has Super+V, takes them.
        press(sock, "c")
        time.sleep(1.0)
        # The Linux program has its place in the dock, which is in the middle of the screen: the others went half a step left.
        s.click(icons[2][0] - (icons[1][0] - icons[0][0]) // 2, icons[2][1])
        time.sleep(1.0)
        press(sock, *typed("echo "))
        s.keys("ctrl", "shift", "v")
        time.sleep(0.5)
        press(sock, *typed(" > /tmp/pasted\n"))
        for _ in range(40):
            out = b.run("cat /tmp/pasted 2>/dev/null")
            if "Linux program" in out:
                break
            time.sleep(0.5)
        need(out, r"^from a Linux program$", "what the Linux program copied, in the Terminal")
        results.append("f. a Linux program from a folder: linux-run put it into the launcher, it opened, and the Terminal pasted what it copied")

        # g. The end of it.
        s.keys("meta_l", "shift", "q")
        scale = cell_scale(b.text(), w, h)
        lines = screen_until(sock, shot, load_face(), w, h, scale, lambda ls: any("cosmo-desktop" in ln for ln in ls), 30.0)
        if not any("cosmo-desktop" in ln for ln in lines):
            raise Fail("the console's text did not come back; the screen's last rows:\n" + "\n".join(lines[-12:]))
        for _ in range(20):
            left = programs(b, "four")
            if not left:
                break
            time.sleep(0.5)
        if left:
            raise Fail(f"still running after the desktop's end: {left}")
        said = b.run("cat /tmp/desktop.log").replace("cat /tmp/desktop.log", "")
        results.append("g. Super+Shift+Q ended the desktop and every program of it, and the console's text was back on the screen")
        if "panic" in said:
            raise Fail(f"the desktop said: {said[-800:]!r}")

        # h. With a login, where that is chosen. (The live system has none: a login shell on the console is what one gives.)
        login = "sh -l -c 'echo after-it' < /dev/console > /tmp/login.log 2>&1"
        need(b.run(login + "; cat /tmp/login.log"), r"^after-it$", "a login shell without the desktop")
        b.run("sh -c 'echo start=yes >> ~/.config/cosmo/desktop.conf'")
        b.run(login + " &")
        s.until(lambda s: s.at(4, 4) == dark and s.at(4, h // 2) != dark, "the desktop with a login shell", 60.0)
        if "after-it" in b.run("cat /tmp/login.log | grep -v cat"):
            raise Fail("the login shell did not wait for the desktop")
        s.keys("meta_l", "shift", "q")
        for _ in range(40):
            out = b.run("cat /tmp/login.log")
            if re.search(r"^after-it$", out, re.M):
                break
            time.sleep(0.5)
        need(out, r"^after-it$", "the login shell after the desktop")
        results.append("h. a login shell on the console started the desktop once that was chosen, and was there when it was left")
        rc = b.finish()
        if rc != install_test.EXIT_SUCCESS:
            raise Fail(f"QEMU exit code {rc}")
    except Fail as e:
        try:
            raise Fail(f"{e}; the desktop said: {b.run('cat /tmp/desktop.log')[-800:]!r}") from e
        finally:
            b.kill()
    except BaseException:
        b.kill()
        raise


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--repo", required=True, help="a package repository with the desktop's package (DESKTOP_REPO)")
    ap.add_argument("--sign-key", required=True, help="the key the build signed it with (PKGSIGN_KEY)")
    ap.add_argument("--lxwin", required=True, help="tests/linux/lxwin.c built (a Linux program with a window)")
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--size", default="1280x800")
    ap.add_argument("--timeout", type=float, default=240.0)
    args = ap.parse_args()
    shutil.rmtree(args.workdir, ignore_errors=True)
    os.makedirs(args.workdir)
    results = []
    try:
        check(args, results)
    except (Fail, subprocess.SubprocessError) as e:
        for r in results:
            print(f"test-desktop: {r}")
        print(f"test-desktop: FAIL: {e} (logs in {args.workdir})")
        return 1
    for r in results:
        print(f"test-desktop: {r}")
    print(f"test-desktop: PASS in {time.monotonic() - T0:.1f}s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
