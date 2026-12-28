#!/usr/bin/env python3
"""The virtio-gpu unit's acceptance test: what the console draws is what
the display shows, at the size the display asks for
(docs/drivers/virtio/testing.md, "virtio-gpu").

    display_test.py --image cosmoos.img --workdir DIR [--size 1920x1080]

The live image boots twice under QEMU with a virtio-gpu-pci of the given
size (QEMU_GPU_SIZE) and QMP on a socket: alone (QEMU_DISPLAY=virtio),
where edk2 gives the loader no linear framebuffer, so every pixel on the
screen is one the kernel's virtio_gpu module had the device show; and
behind the firmware's own framebuffer (QEMU_DISPLAY=both, Parallels
Desktop's shape), where fbcon starts on that framebuffer and moves. At the shell prompt
the test echoes a marker line, then takes QEMU's `screendump` and reads
the screen back as text: each cell (8x16, or 16x32 at 3840x2160, the
size fbcon reports) is matched against the kernel's
own face (tools/mkfont.py), ink being any channel above half. It requires:

  a. the driver's line `virtio-gpu: ...: scanout 0 WxH` for the size asked,
     on the serial console (printed after the move: the move must leave
     the other console sinks working; in `both`, fbcon's first line on the
     firmware's framebuffer before it);
  b. a screenshot of exactly WxH pixels;
  c. the marker line, and the prompt that echoed it, in the decoded text,
     and no cell that matches no glyph; and the marker on the serial
     console.
  f. in `virtio`, a display change: a VNC client on the GPU's display
     (QEMU_EXTRA's -vnc) asks for another size (SetDesktopSize), which
     QEMU passes to the device as VIRTIO_GPU_EVENT_DISPLAY, as Parallels
     does when its window is resized. The driver must follow it (its
     `scanout 0 WxH` line for the new size), and the new WxH screen must
     read back with the marker and its command still on it (fbcon carries
     the screen across the switch).

  g. in `virtio`, an editor on that screen, from the machine's keyboard:
     `clear` leaves the prompt on the first row and nothing else; then vi,
     typed at through QMP, must put on the screen, with the cursor where it
     belongs, and in the file what the arrows, Home, End, Delete, Caps Lock
     and a key held down make of three lines (docs/kernel/tty/design.md,
     "The console's keys").

  h. in all three shapes (`on` is the firmware's framebuffer alone), a
     program that has the screen (/dev/display, /dev/input:
     userland/system/screentest.cee): its picture is on the whole screen,
     with nothing of the console's, a square follows the mouse and the tablet, and after
     Escape the console's text is back. In `virtio` the display also changes
     twice while the program has it: it is told, and its picture is on the
     new screen.

With --panic-image (a CRASH_TEST=1 image; x86-64, where QEMU_DEBUG_EXIT=0
leaves the exit device out so a panic halts with QEMU running):

  d. that kernel's deliberate fault reaches the screen: after `halting.`
     on the serial console the decoded screen has the `KERNEL PANIC` line,
     which only fbcon's panic flush can have sent (no thread runs then).

With --panic-lockdep-image (a debug CRASH_TEST=3 image, x86-64):

  e. the same for a panic raised while another CPU owns lockdep's own
     lock: the flush uses no tracked lock (virtq_add_panic), so it neither
     waits for that owner nor keeps the serial sink after it waiting.

Exit 0 PASS, 1 FAIL.
"""

import argparse
import importlib.util
import json
import os
import re
import shutil
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import install_test  # noqa: E402
from install_test import Boot, Fail, need  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
T0 = time.monotonic()


def load_face():
    """{16 row bytes: character} from tools/mkfont.py, the kernel's face."""
    spec = importlib.util.spec_from_file_location("mkfont", os.path.join(ROOT, "tools", "mkfont.py"))
    mkfont = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mkfont)
    face = {}
    for code, _, rows in mkfont.table(mkfont.parse()):
        if code is not None:
            face[tuple(rows)] = chr(code)
    # The cursor's cell, and reverse video: the same characters, inverted. A
    # space's is the full block, which nothing here draws.
    for rows, ch in list(face.items()):
        if ord(ch) < 0x80:
            face[tuple(r ^ 0xff for r in rows)] = ch
    return face


def qmp(path, command, arguments=None):
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(30)
    s.connect(path)
    f = s.makefile("rw")
    json.loads(f.readline())   # the greeting
    for cmd in ({"execute": "qmp_capabilities"}, {"execute": command, "arguments": arguments or {}}):
        f.write(json.dumps(cmd) + "\n")
        f.flush()
        while True:
            reply = json.loads(f.readline())
            if "return" in reply or "error" in reply:
                break
        if "error" in reply:
            raise Fail(f"QMP {cmd['execute']}: {reply['error']}")
    s.close()


def vnc_resize(path, w, h):
    """Ask QEMU's VNC server for a w x h display (RFB 3.8, no
    authentication, the ExtendedDesktopSize extension's SetDesktopSize).
    QEMU hands it to the display's device as its UI size; for virtio-gpu
    that is the display-change event. Returns QEMU's status for it."""
    import struct
    try:
        return vnc_resize_on(path, w, h, struct)
    except OSError as e:   # no socket, a reset, a timeout: the test's own failure
        raise Fail(f"VNC on {path}: {e}") from e


def vnc_resize_on(path, w, h, struct):
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(30)

    def recv(n):
        b = b""
        while len(b) < n:
            chunk = s.recv(n - len(b))
            if not chunk:
                raise Fail("VNC: the server closed the connection")
            b += chunk
        return b

    try:
        s.connect(path)
        if not recv(12).startswith(b"RFB 003."):
            raise Fail("VNC: not an RFB server")
        s.sendall(b"RFB 003.008\n")
        types = recv(recv(1)[0])
        if 1 not in types:
            raise Fail(f"VNC: no 'None' security type in {list(types)}")
        s.sendall(b"\x01")
        if struct.unpack(">I", recv(4))[0] != 0:
            raise Fail("VNC: security handshake failed")
        s.sendall(b"\x01")   # ClientInit: shared
        recv(20)
        recv(struct.unpack(">I", recv(4))[0])   # the desktop's name
        # SetEncodings: raw, and the ExtendedDesktopSize pseudo-encoding
        # (-308), without which SetDesktopSize is not accepted.
        s.sendall(struct.pack(">BxHii", 2, 2, 0, -308))
        # SetDesktopSize: one screen, id 0, at 0,0.
        s.sendall(struct.pack(">BxHHBx", 251, w, h, 1) + struct.pack(">IHHHHI", 0, 0, 0, w, h, 0))
        # The answer is a FramebufferUpdate with one ExtendedDesktopSize
        # rectangle (encoding -308): its y is the status, 0 or 4 when the
        # request was taken (4: forwarded to the device).
        while True:
            kind = recv(1)[0]
            if kind != 0:
                raise Fail(f"VNC: unexpected server message {kind}")
            recv(1)
            for _ in range(struct.unpack(">H", recv(2))[0]):
                x, y, rw, rh, enc = struct.unpack(">HHHHi", recv(12))
                if enc == -308:
                    n = recv(4)[0]
                    recv(n * 16)
                    return y
                if enc != 0:
                    raise Fail(f"VNC: unexpected rectangle encoding {enc}")
                raise Fail("VNC: pixels before the resize's answer")   # none were asked for
    finally:
        s.close()


def read_ppm(path):
    data = open(path, "rb").read()
    m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", data)
    if not m:
        raise Fail(f"{path}: not a binary PPM")
    w, h = int(m.group(1)), int(m.group(2))
    return w, h, data[m.end():]


def decode(w, h, px, face, scale=1):
    """The screen as text lines; '\\0' for a cell that matches no glyph.
    At `scale` each font pixel is a scale x scale block (fbcon_scale); its
    top-left pixel is read."""
    lines = []
    cw, ch = 8 * scale, 16 * scale
    for row in range(h // ch):
        chars = []
        for col in range(w // cw):
            rows = []
            for y in range(16):
                bits = 0
                base = ((row * ch + y * scale) * w + col * cw) * 3
                for x in range(8):
                    p = base + 3 * x * scale
                    if max(px[p:p + 3]) > 0x80:
                        bits |= 0x80 >> x
                rows.append(bits)
            chars.append(face.get(tuple(rows), "\0"))
        lines.append("".join(chars).rstrip())
    return lines


def cell_scale(log, w, h):
    """fbcon's cell size on the WxH surface, from its own line, as a
    multiple of the 8x16 face (fbcon_scale: 2 at 3840x2160)."""
    cells = re.findall(r"^\[ INFO\] fbcon: \d+x\d+ cells of (\d+)x(\d+) pixels on a (\d+)x(\d+) surface", log, re.M)
    sizes = [(int(cw), int(ch)) for cw, ch, sw, sh in cells if (int(sw), int(sh)) == (w, h)]
    if not sizes:
        raise Fail(f"no fbcon line for a {w}x{h} surface")
    cw, ch = sizes[-1]
    if cw % 8 or ch != 2 * cw:
        raise Fail(f"fbcon's cells are {cw}x{ch}, not a multiple of the 8x16 face")
    return cw // 8


def screen(sock, path, face, w, h, scale):
    qmp(sock, "screendump", {"filename": path, "device": "gpu0"})   # the virtio-gpu (qemu-run.sh), not the VGA
    sw, sh, px = read_ppm(path)
    if (sw, sh) != (w, h):
        raise Fail(f"the screen is {sw}x{sh}, not {w}x{h}")
    return decode(sw, sh, px, face, scale)


def screen_until(sock, path, face, w, h, scale, shown, budget=10.0):
    """Screendumps until `shown(lines)` holds or `budget` seconds pass;
    the last screen either way, for the caller's verdict. The serial
    console leads the screen: the driver's thread flushes what fbcon drew
    every 16 ms, so one screendump right after a serial line can be early
    (CosmoReview, PR #387)."""
    deadline = time.monotonic() + budget
    while True:
        lines = screen(sock, path, face, w, h, scale)
        if shown(lines) or time.monotonic() > deadline:
            return lines
        time.sleep(0.25)


def lockdep_held_elsewhere(line):
    """The seam's word, read back after its store: not free, and not this
    CPU's (an owner is its CPU's id + 1); and another CPU (id + 1) seen
    waiting on it in lockdep's raw lock. Without the hold the panic is an
    ordinary one and check e would test nothing new; without the waiter the
    race it guards against was not run."""
    m = re.search(r"\(owner word (\d+), this CPU's (\d+), CPU (\d+) waiting on it\)", line)
    if not m:
        raise Fail(f"panic-lockdep: the panic does not report lockdep's owner word and its waiter: {line!r}")
    owner, this, waiter = int(m.group(1)), int(m.group(2)), int(m.group(3))
    if owner == 0 or owner == this:
        raise Fail(f"panic-lockdep: lockdep's lock was not held by another CPU (owner word {owner}, this CPU's {this})")
    if waiter in (0, this, owner):
        raise Fail(f"panic-lockdep: no other CPU waited on lockdep's lock (CPU {waiter})")


def panic_screen(args, face, image, name, what, message, check=None):
    w, h = (int(v) for v in args.size.split("x"))
    sock = os.path.join(args.workdir, f"qmp-{name}.sock")
    b = Boot(name, image, args.workdir,
             {"QEMU_DISPLAY": "virtio", "QEMU_GPU_SIZE": args.size, "QEMU_QMP": sock, "QEMU_DEBUG_EXIT": "0"},
             args.timeout)
    try:
        deadline = time.monotonic() + args.timeout
        while not re.search(r"^halting\.", b.text(), re.M):
            if time.monotonic() > deadline:
                raise Fail(f"{name}: the crash-test kernel did not panic (no `halting.` on the serial console)")
            time.sleep(0.2)
        need(b.text(), r"^\[ INFO\] virtio-gpu: \S+: scanout 0 ", "the virtio-gpu driver before the panic")
        # The panic flushed as it wrote; nothing changes after `halting.`.
        lines = screen_until(sock, os.path.join(args.workdir, f"{name}.ppm"), face, w, h, cell_scale(b.text(), w, h),
                             lambda ls: any(ln.startswith("KERNEL PANIC: " + message) for ln in ls))
        line = re.search(r"^KERNEL PANIC: " + re.escape(message) + r".*$", b.text(), re.M)
        if not line:   # another panic, or this one torn by another CPU's words: what was said, for whoever reads this
            text = b.text()
            raise Fail(f"{name}: not the crash test's own panic, {message!r}, but:\n" + text[max(0, text.find("KERNEL PANIC") - 1000):])
        if check is not None:
            check(line.group(0))
        hit = [ln for ln in lines if ln.startswith("KERNEL PANIC: " + message)]
        if not hit:
            raise Fail(f"{name}: the panic is not on the screen; its last rows:\n" + "\n".join(lines[-12:]))
        return f"{what} is on the screen: {hit[0].strip()[:80]!r}"
    finally:
        b.kill()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--image", required=True)
    ap.add_argument("--workdir", required=True)
    ap.add_argument("--size", default="1920x1080")
    ap.add_argument("--timeout", type=float, default=180.0)
    ap.add_argument("--panic-image", help="a CRASH_TEST=1 image: check the panic reaches the screen")
    ap.add_argument("--panic-lockdep-image",
                    help="a debug CRASH_TEST=3 image: the same with lockdep's own lock owned by another CPU")
    args = ap.parse_args()
    shutil.rmtree(args.workdir, ignore_errors=True)
    os.makedirs(args.workdir)
    want_w, want_h = (int(v) for v in args.size.split("x"))
    face = load_face()
    results = []
    try:
        for shape in ("virtio", "both"):
            check_shape(args, face, shape, want_w, want_h, results)
        firmware_screen(args, face, results)
        if args.panic_image:
            results.append(panic_screen(args, face, args.panic_image, "panic", "d. the crash-test kernel's panic",
                                        "page fault: kernel write at 0xffff900000000000"))
        if args.panic_lockdep_image:
            results.append(panic_screen(args, face, args.panic_lockdep_image, "panic-lockdep",
                                        "e. with lockdep's lock held by another CPU, the panic",
                                        "crash test: lockdep's lock is held by another CPU",
                                        check=lockdep_held_elsewhere))
    except Fail as e:
        for r in results:
            print(f"test-display: {r}")
        print(f"test-display: FAIL: {e} (logs in {args.workdir})")
        return 1
    for r in results:
        print(f"test-display: {r}")
    print(f"test-display: PASS in {time.monotonic() - T0:.1f}s")
    return 0


def check_shape(args, face, shape, want_w, want_h, results):
    """One boot. `virtio`: the GPU alone (the loader has no framebuffer).
    `both`: the firmware's framebuffer first, the GPU second, as on
    Parallels -- fbcon starts on the first and moves, and the serial
    console must keep working past the move."""
    sock = os.path.join(args.workdir, f"qmp-{shape}.sock")
    shot = os.path.join(args.workdir, f"screen-{shape}.ppm")
    vnc = os.path.join(args.workdir, f"vnc-{shape}.sock")
    env = {"QEMU_DISPLAY": shape, "QEMU_GPU_SIZE": args.size, "QEMU_QMP": sock}
    extra = os.environ.get("QEMU_EXTRA", "") + mouse()
    if shape == "virtio":
        extra += f" -vnc unix:{vnc},display=gpu0"   # check f's display change, after whatever the caller passes
    env["QEMU_EXTRA"] = extra.strip()
    b = Boot(shape, args.image, args.workdir, env, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        log = b.text()
        if shape == "both":
            fb = need(log, r"^\[ INFO\] fbcon: (\d+)x(\d+) cells of \d+x\d+ pixels at 0x",
                      "fbcon on the firmware's framebuffer first")
            first = f"{fb.group(1)}x{fb.group(2)} cells on the firmware's framebuffer, then "
        else:
            need(log, r"^\[ INFO\] framebuffer: none; the console is the serial port alone$",
                 "the loader's refusal of the Blt-only mode")
            first = ""
        # Printed after the console moved: on the serial console only if
        # the move kept the sinks after fbcon's on the list.
        m = need(log, r"^\[ INFO\] virtio-gpu: (\S+): scanout 0 (\d+)x(\d+), resource \d+ in (\d+) chunk\(s\)$",
                 "the virtio-gpu driver's scanout")
        if (int(m.group(2)), int(m.group(3))) != (want_w, want_h):
            raise Fail(f"{shape}: the driver set {m.group(2)}x{m.group(3)}, the device offered {args.size}")

        # The marker and its command line each fit one row, so neither
        # wraps at a narrow size (80 columns at 640x480, the smallest
        # QEMU's firmware boots): the prompt, `echo '` and the closing
        # quote take 14 of them.
        scale = cell_scale(log, want_w, want_h)
        cols = want_w // (8 * scale)
        marker = f"display-check {shape} {os.getpid() % 100000:05d}: the quick brown fox jumps over 0123456789"
        marker = marker[:max(16, min(len(marker), cols - 15))].rstrip()
        out = b.run(f"echo '{marker}'")
        need(out, "^" + re.escape(marker) + "$", "the marker on the serial console")
        lines = screen_until(sock, shot, face, want_w, want_h, scale, lambda ls: marker in ls)

        bad = [(i, ln) for i, ln in enumerate(lines) if "\0" in ln]
        if bad:
            raise Fail(f"{shape}: {len(bad)} screen row(s) hold a cell that is no glyph, the first row {bad[0][0]}: "
                       f"{bad[0][1].replace(chr(0), '?')!r}")
        if marker not in lines:
            text = "\n".join(lines[-12:])
            raise Fail(f"{shape}: the marker is not on the screen; its last rows:\n{text}")
        at = lines.index(marker)
        if not any(marker in ln and ln.startswith(("cosmo$ ", "/ # ", "# ")) for ln in lines[max(0, at - 2):at]):
            raise Fail(f"{shape}: the command line is not above the marker: {lines[max(0, at - 2):at]!r}")
        used = sum(1 for ln in lines if ln)
        results.append(f"{shape}: {first}{m.group(1)} scanout 0 {args.size} in {m.group(4)} chunk(s); the "
                       f"{want_w}x{want_h} screendump reads back as text in {8 * scale}x{16 * scale} cells ({used} non-blank rows of {len(lines)}), "
                       f"the marker at row {at} under its command, and on the serial console")
        if shape == "virtio":
            check_colour(b, sock, shot, face, want_w, want_h, scale, results)
            check_editor(b, sock, shot, face, want_w, want_h, scale, results)
            check_program(b, sock, shot, face, want_w, want_h, "gpu0", shape, results, vnc)
            b.run(f"echo '{marker}'")   # the editor's `clear` took it away
            check_resize(args, face, b, sock, vnc, want_w, want_h, marker, results)
        else:
            check_program(b, sock, shot, face, want_w, want_h, "gpu0", shape, results)
        rc = b.finish()
        if rc != install_test.EXIT_SUCCESS:
            raise Fail(f"{shape}: QEMU exit code {rc}")
    except BaseException:
        b.kill()
        raise


def check_colour(b, sock, shot, face, w, h, scale, results):
    """fbcon obeys colour escapes (docs/kernel/diagnostics/design.md,
    "Colours and escapes"): a word printed bright red is drawn in red, and
    the reset after it puts the next word back in the default grey; the
    escapes themselves draw nothing. Its pixels are read, not just its
    glyphs, which decode() finds in any colour."""
    out = b.run("printf 'colour-check \\033[1;31mRED\\033[0m grey\\n'")
    need(out, r"colour-check \x1b\[1;31mRED\x1b\[0m grey", "the escapes on the serial console, as written")
    lines = screen_until(sock, shot, face, w, h, scale, lambda ls: "colour-check RED grey" in ls)
    if "colour-check RED grey" not in lines:
        raise Fail("colour: 'colour-check RED grey' is not on the screen (an escape drew something?); its last rows:\n"
                   + "\n".join(lines[-6:]))
    row = lines.index("colour-check RED grey")
    _, _, px = read_ppm(shot)
    cw, ch = 8 * scale, 16 * scale

    def colours(col0, ncols):
        seen = set()
        for y in range(row * ch, (row + 1) * ch):
            for x in range(col0 * cw, (col0 + ncols) * cw):
                p = (y * w + x) * 3
                if max(px[p:p + 3]) > 0x80:
                    seen.add(tuple(px[p:p + 3]))
        return seen

    red = colours(len("colour-check "), 3)
    grey = colours(len("colour-check RED "), 4)
    if not red or any(not (r > 0xc0 and g < 0x80 and bl < 0x80) for r, g, bl in red):
        raise Fail(f"colour: 'RED' is drawn in {sorted(red)}, not bright red")
    if not grey or any(not (abs(r - g) < 8 and abs(g - bl) < 8) for r, g, bl in grey):
        raise Fail(f"colour: 'grey' after the reset is drawn in {sorted(grey)}, not grey")
    results.append(f"colour: ESC [ 1 ; 31 m drew 'RED' in {sorted(red)[0]} and ESC [ 0 m the next word in "
                   f"{sorted(grey)[0]}, at row {row}, the escapes themselves drawing nothing")


def press(sock, *keys, held=60):
    """Keys on the machine's keyboard, each pressed and let go: QEMU's names
    for them, or `shift-` before one."""
    for key in keys:
        names = key.split("-", 1) if key.startswith("shift-") else [key]
        qmp(sock, "send-key", {"keys": [{"type": "qcode", "data": k} for k in names], "hold-time": held})
        time.sleep(held / 1000 + 0.06)   # the release, and a guest that polls behind it


def write_keys(text):
    names = {" ": "spc", "/": "slash", ".": "dot", ":": "shift-semicolon", "!": "shift-1", "\n": "ret"}
    return [names.get(c, c) for c in text]


def check_editor(b, sock, shot, face, w, h, scale, results):
    """g: `clear`, then vi from the keyboard."""
    rows = h // (16 * scale)

    def wait(shown, what):
        lines = screen_until(sock, shot, face, w, h, scale, shown, budget=30.0)
        if not shown(lines):
            raise Fail(f"editor: {what}; the screen's rows:\n" + "\n".join(ln for ln in lines if ln))
        return lines

    b.run("clear")
    lines = wait(lambda ls: ls[0].startswith(("cosmo$", "/ #", "#")) and not any(ls[1:]), "`clear` left something")
    prompt = lines[0]
    press(sock, *write_keys("vi /tmp/keys\n"))
    wait(lambda ls: ls[1] == "~" and ls[rows - 2] == "~" and "/tmp/keys" in ls[rows - 1], "vi did not draw its screen")
    press(sock, *write_keys("ione\ntwo\ntree"))
    press(sock, "left", "left", "left", "h")
    press(sock, "up", "home", *write_keys("2 "), "end", *write_keys("!"))
    press(sock, "up", "home", "delete", "caps_lock", "a", "caps_lock", "b")
    press(sock, "x", held=1200)
    want = re.compile(r"^Ab(x+)ne$")
    lines = wait(lambda ls: want.match(ls[0]) and ls[1] == "2 two!" and ls[2] == "three" and ls[3] == "~", "vi shows other text")
    # The guest may be behind: the key has been let go here, and its last repeats are still to be drawn.
    while True:
        time.sleep(1)
        before, lines = lines, screen(sock, shot, face, w, h, scale)
        if lines == before:
            break
    held = len(want.match(lines[0]).group(1))
    # Half a second, then about thirty a second: twenty or so. The machine is emulated on a shared one: a few will do.
    if not 4 <= held <= 40:
        raise Fail(f"editor: a key held for 1.2 s made {held} characters")
    _, _, px = read_ppm(shot)
    cw, ch = 8 * scale, 16 * scale
    # Every character's top left pixel is blank, so it is lit in a cell drawn inverted and in no other.
    lit = [(c, r) for r in range(4) for c in range(w // cw) if max(px[(r * ch * w + c * cw) * 3:][:3]) > 0x80]
    if lit != [(held + 2, 0)]:
        raise Fail(f"editor: the cursor is at {lit}, not in column {held + 2} of the first row")
    press(sock, "esc")
    time.sleep(0.5)
    press(sock, *write_keys(":wq\n"))
    wait(lambda ls: ls[rows - 1].startswith(prompt.split()[0]), "no prompt after vi")
    b.wait_prompt("vi")
    out = b.run("cat /tmp/keys")
    need(out, rf"^Ab{'x' * held}ne\r?\n2 two!\r?\nthree\r?$", "the file that vi wrote")
    results.append(f"editor: `clear` left the prompt alone; vi, typed at on the machine's keyboard, drew {rows} rows and wrote what "
                   f"the arrows, Home, End, Delete, Caps Lock and a held key ({held} characters in 1.2 s) made of three lines, the "
                   "cursor after the last one typed")


def mouse():
    """A mouse for the machine that has none of its own (x86-64's is the PS/2 one), and a tablet, which tells places."""
    return (" -device usb-mouse" if os.environ.get("QEMU_ARCH") == "aarch64" else "") + " -device usb-tablet"


SQUARE = 32   # screentest.cee's SIDE
GREY, WHITE = (0x60, 0x60, 0x60), (0xff, 0xff, 0xff)


def picture(w, h, square=None):
    """screentest's picture as a PPM's pixels, with the pointer's square at `square`."""
    px = bytearray(bytes(GREY) * (w * h))

    def put(x, y, colour):
        for row in range(y, y + SQUARE):
            px[(row * w + x) * 3:(row * w + x + SQUARE) * 3] = bytes(colour) * SQUARE

    for x, y, colour in ((0, 0, (0xff, 0, 0)), (w - SQUARE, 0, (0, 0xff, 0)), (0, h - SQUARE, (0, 0, 0xff)),
                         (w - SQUARE, h - SQUARE, WHITE)):
        put(x, y, colour)
    if square is not None:
        put(*square, WHITE)
    return bytes(px)


def shows(sock, shot, device, w, h, squares, what):
    """Screendumps until the screen is screentest's picture of w x h, the pointer's square at each place of `squares`."""
    want = bytearray(picture(w, h))
    for at in squares:
        with_square = picture(w, h, at)
        for row in range(at[1], at[1] + SQUARE):
            a, z = (row * w + at[0]) * 3, (row * w + at[0] + SQUARE) * 3
            want[a:z] = with_square[a:z]
    want = bytes(want)
    deadline = time.monotonic() + 30
    while True:
        qmp(sock, "screendump", {"filename": shot, **({"device": device} if device else {})})
        sw, sh, px = read_ppm(shot)
        if (sw, sh) == (w, h) and px[:len(want)] == want:
            return
        if time.monotonic() > deadline:
            if (sw, sh) != (w, h):
                raise Fail(f"program: {what}: the screen is {sw}x{sh}, not {w}x{h}")
            bad = [i for i in range(w * h) if px[i * 3:i * 3 + 3] != want[i * 3:i * 3 + 3]]
            raise Fail(f"program: {what}: {len(bad)} pixels are not the program's, the first at "
                       f"{bad[0] % w},{bad[0] // w}: {tuple(px[bad[0] * 3:bad[0] * 3 + 3])} ({shot})")
        time.sleep(0.25)


def check_program(b, sock, shot, face, w, h, device, shape, results, vnc=None):
    """h: a program with the screen."""
    start = b.mark()
    b.type("/sbin/screentest")
    at = b.wait_text(b"SCREENTEST: drawn", start, "the program's picture")
    shows(sock, shot, device, w, h, [], f"{shape}: its picture")
    # The pointer: the square goes from the middle, and every place it was at stays white.
    places = []
    x, y = w // 2, h // 2
    for dx, dy in ((-40, 30), (-40, 30), (90, -20)):
        qmp(sock, "input-send-event", {"events": [{"type": "rel", "data": {"axis": "x", "value": dx}},
                                                   {"type": "rel", "data": {"axis": "y", "value": dy}}]})
        x, y = x + dx, y + dy
        places.append((x, y))
        shows(sock, shot, device, w, h, places, f"{shape}: the pointer's square at {x},{y}")
    for ax, ay in ((0x7fff, 0x2000), (0x3001, 0x5555)):   # of 0x7fff each way
        qmp(sock, "input-send-event", {"events": [{"type": "abs", "data": {"axis": "x", "value": ax}},
                                                   {"type": "abs", "data": {"axis": "y", "value": ay}}]})
        x, y = (at * 65535 // 0x7fff * (side - SQUARE) // 65535 for at, side in ((ax, w), (ay, h)))
        places.append((x, y))
        shows(sock, shot, device, w, h, places, f"{shape}: the square at the tablet's place, {x},{y}")
    changes = ""
    if vnc is not None:
        other = (800, 600) if (w, h) != (800, 600) else (1024, 768)
        for nw, nh in (other, (w, h)):
            status = vnc_resize(vnc, nw, nh)
            if status not in (0, 4):
                raise Fail(f"program: QEMU refused SetDesktopSize {nw}x{nh} (status {status})")
            at = b.wait_text(f"SCREENTEST: now {nw}x{nh} ".encode(), at, "the program to be told of the new size")
            at = b.wait_text(b"SCREENTEST: drawn again", at, "the program's new picture")
            shows(sock, shot, device, nw, nh, [], f"{shape}: its picture at the new size")
        changes = f", and followed the display to {other[0]}x{other[1]} and back to {w}x{h}"
    press(sock, "esc")
    b.wait_text(b"SCREENTEST: PASS", at, "the program's end")
    b.wait_prompt("screentest")
    scale = cell_scale(b.text(), w, h) if device else None
    if scale is not None:
        lines = screen_until(sock, shot, face, w, h, scale, lambda ls: "SCREENTEST: PASS" in ls)
        if "SCREENTEST: PASS" not in lines:
            raise Fail(f"program: {shape}: the console's text did not come back; its last rows:\n" + "\n".join(lines[-12:]))
    results.append(f"program: {shape}: a program had the {w}x{h} screen, all of it and nothing of the console's, moved a square "
                   f"with the mouse and the tablet{changes}; after Escape the console's text was back")
    return scale


def firmware_screen(args, face, results):
    """h on the firmware's framebuffer, with no driver's."""
    sock = os.path.join(args.workdir, "qmp-on.sock")
    shot = os.path.join(args.workdir, "screen-on.ppm")
    b = Boot("on", args.image, args.workdir, {"QEMU_DISPLAY": "on", "QEMU_QMP": sock,
             "QEMU_EXTRA": (os.environ.get("QEMU_EXTRA", "") + mouse()).strip()}, args.timeout)
    try:
        b.wait_prompt("the first prompt")
        m = need(b.text(), r"^\[ INFO\] fbcon: (\d+)x(\d+) cells of (\d+)x(\d+) pixels at 0x", "fbcon on the firmware's framebuffer")
        qmp(sock, "screendump", {"filename": shot})
        w, h, _ = read_ppm(shot)
        check_program(b, sock, shot, face, w, h, None, "on", results)
        deadline = time.monotonic() + 10
        while True:
            qmp(sock, "screendump", {"filename": shot})
            lines = decode(*read_ppm(shot), face, int(m.group(3)) // 8)
            if "SCREENTEST: PASS" in lines:
                break
            if time.monotonic() > deadline:
                raise Fail("program: on: the console's text did not come back; its last rows:\n" + "\n".join(lines[-12:]))
            time.sleep(0.25)
        rc = b.finish()
        if rc != install_test.EXIT_SUCCESS:
            raise Fail(f"on: QEMU exit code {rc}")
    except BaseException:
        b.kill()
        raise


def check_resize(args, face, b, sock, vnc, w0, h0, marker, results):
    """f: a display change through QEMU's VNC server, followed."""
    w, h = (1024, 768) if (w0, h0) != (1024, 768) else (800, 600)
    start = len(b.text())   # the screen may have had this size before
    status = vnc_resize(vnc, w, h)
    if status not in (0, 4):
        raise Fail(f"resize: QEMU refused SetDesktopSize {w}x{h} (status {status})")
    want = re.compile(rf"^\[ INFO\] virtio-gpu: (\S+): scanout 0 {w}x{h}, resource (\d+) in \d+ chunk\(s\)$", re.M)
    deadline = time.monotonic() + 30
    while not want.search(b.text(), start):
        if time.monotonic() > deadline:
            raise Fail(f"resize: the driver did not follow the display to {w}x{h} in 30 s")
        time.sleep(0.2)
    m = want.search(b.text(), start)
    shot = os.path.join(args.workdir, "screen-resized.ppm")
    scale = cell_scale(b.text(), w, h)
    lines = screen_until(sock, shot, face, w, h, scale, lambda ls: marker in ls)
    bad = [(i, ln) for i, ln in enumerate(lines) if "\0" in ln]
    if bad:
        raise Fail(f"resize: {len(bad)} screen row(s) hold a cell that is no glyph, the first row {bad[0][0]}")
    if marker not in lines:
        text = "\n".join(lines[-12:])
        raise Fail(f"resize: the marker did not move to the {w}x{h} screen; its last rows:\n{text}")
    at = lines.index(marker)
    if not any(marker in ln for ln in lines[max(0, at - 2):at]):
        raise Fail(f"resize: the command line is not above the marker: {lines[max(0, at - 2):at]!r}")
    results.append(f"virtio: a VNC SetDesktopSize {w}x{h} (QEMU status {status}) followed by {m.group(1)}: "
                   f"resource {m.group(2)}, the {w}x{h} screendump has the marker at row {at} under its command")


if __name__ == "__main__":
    sys.exit(main())
