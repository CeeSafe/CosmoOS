"""A small Wayland client for the desktop's tests: the protocol's messages, windows of one colour, and what came back.

It speaks the wire itself, so that it can also say what no library would."""
import array
import mmap
import os
import socket
import struct

# The requests used here: object kind -> name -> (number, argument signature). The letters: u uint, i int, f 24.8 fixed,
# s text, n a new object, o an object, h a file.
REQUESTS = {
    "wl_display": {"sync": (0, "n"), "get_registry": (1, "n")},
    "wl_registry": {"bind": (0, "usun")},
    "wl_compositor": {"create_surface": (0, "n"), "create_region": (1, "n")},
    "wl_region": {"destroy": (0, ""), "add": (1, "iiii"), "subtract": (2, "iiii")},
    "wl_subcompositor": {"get_subsurface": (1, "noo")},
    "wl_subsurface": {"destroy": (0, ""), "set_position": (1, "ii"), "place_above": (2, "o"), "place_below": (3, "o")},
    "wl_shm": {"create_pool": (0, "nhi")},
    "wl_shm_pool": {"create_buffer": (0, "niiiiu"), "destroy": (1, ""), "resize": (2, "i")},
    "wl_buffer": {"destroy": (0, "")},
    "wl_surface": {"destroy": (0, ""), "attach": (1, "oii"), "damage": (2, "iiii"), "frame": (3, "n"),
                   "set_input_region": (5, "o"), "commit": (6, ""), "set_buffer_scale": (8, "i"), "damage_buffer": (9, "iiii")},
    "wl_seat": {"get_pointer": (0, "n"), "get_keyboard": (1, "n")},
    "wl_pointer": {"set_cursor": (0, "uoii"), "release": (1, "")},
    "wl_keyboard": {"release": (0, "")},
    "xdg_wm_base": {"destroy": (0, ""), "create_positioner": (1, "n"), "get_xdg_surface": (2, "no"), "pong": (3, "u")},
    "xdg_positioner": {"destroy": (0, ""), "set_size": (1, "ii"), "set_anchor_rect": (2, "iiii"), "set_anchor": (3, "u"),
                       "set_gravity": (4, "u"), "set_constraint_adjustment": (5, "u"), "set_offset": (6, "ii")},
    "xdg_surface": {"destroy": (0, ""), "get_toplevel": (1, "n"), "get_popup": (2, "noo"), "set_window_geometry": (3, "iiii"),
                    "ack_configure": (4, "u")},
    "xdg_toplevel": {"destroy": (0, ""), "set_parent": (1, "o"), "set_title": (2, "s"), "set_app_id": (3, "s"),
                     "move": (5, "ou"), "resize": (6, "ouu"), "set_max_size": (7, "ii"), "set_min_size": (8, "ii"),
                     "set_maximized": (9, ""), "unset_maximized": (10, ""), "set_fullscreen": (11, "o"),
                     "unset_fullscreen": (12, ""), "set_minimized": (13, "")},
    "xdg_popup": {"destroy": (0, ""), "grab": (1, "ou"), "reposition": (2, "ou")},
    "zxdg_decoration_manager_v1": {"get_toplevel_decoration": (1, "no")},
    "zxdg_toplevel_decoration_v1": {"destroy": (0, ""), "set_mode": (1, "u")},
    "wl_data_device_manager": {"create_data_source": (0, "n"), "get_data_device": (1, "no")},
    "wl_data_source": {"offer": (0, "s"), "destroy": (1, "")},
    "wl_data_device": {"set_selection": (1, "ou")},
    "wl_data_offer": {"receive": (1, "sh"), "destroy": (2, "")},
    "wp_viewporter": {"get_viewport": (1, "no")},
    "wp_viewport": {"destroy": (0, ""), "set_source": (1, "ffff"), "set_destination": (2, "ii")},
    "wp_cursor_shape_manager_v1": {"get_pointer": (1, "no")},
    "wp_cursor_shape_device_v1": {"set_shape": (1, "uu")},
}
# The events, by their numbers.
EVENTS = {
    "wl_display": [("error", "ous"), ("delete_id", "u")],
    "wl_registry": [("global", "usu"), ("global_remove", "u")],
    "wl_callback": [("done", "u")],
    "wl_shm": [("format", "u")],
    "wl_buffer": [("release", "")],
    "wl_surface": [("enter", "o"), ("leave", "o")],
    "wl_output": [("geometry", "iiiiissi"), ("mode", "uiii"), ("done", ""), ("scale", "i"), ("name", "s")],
    "wl_seat": [("capabilities", "u"), ("name", "s")],
    "wl_pointer": [("enter", "uoff"), ("leave", "uo"), ("motion", "uff"), ("button", "uuuu"), ("axis", "uuf"), ("frame", ""),
                   ("axis_source", "u"), ("axis_stop", "uu"), ("axis_discrete", "ui")],
    "wl_keyboard": [("keymap", "uhu"), ("enter", "uoa"), ("leave", "uo"), ("key", "uuuu"), ("modifiers", "uuuuu"),
                    ("repeat_info", "ii")],
    "xdg_wm_base": [("ping", "u")],
    "xdg_surface": [("configure", "u")],
    "xdg_toplevel": [("configure", "iia"), ("close", "")],
    "xdg_popup": [("configure", "iiii"), ("popup_done", ""), ("repositioned", "u")],
    "zxdg_toplevel_decoration_v1": [("configure", "u")],
    "wl_data_source": [("target", "s"), ("send", "sh"), ("cancelled", "")],
    "wl_data_device": [("data_offer", "N"), ("enter", "uoffo"), ("leave", ""), ("motion", "uff"), ("drop", ""), ("selection", "o")],
    "wl_data_offer": [("offer", "s")],
}
MAKES = {"get_registry": "wl_registry", "sync": "wl_callback", "create_surface": "wl_surface", "create_region": "wl_region",
         "get_subsurface": "wl_subsurface", "create_pool": "wl_shm_pool", "create_buffer": "wl_buffer", "frame": "wl_callback",
         "get_keyboard": "wl_keyboard", "create_positioner": "xdg_positioner", "get_xdg_surface": "xdg_surface",
         "get_toplevel": "xdg_toplevel", "get_popup": "xdg_popup", "get_toplevel_decoration": "zxdg_toplevel_decoration_v1",
         "create_data_source": "wl_data_source", "get_data_device": "wl_data_device", "get_viewport": "wp_viewport"}


class Thing:
    def __init__(self, client, number, kind):
        self.client, self.number, self.kind = client, number, kind

    def __getattr__(self, name):
        requests = REQUESTS.get(self.kind, {})
        if name.startswith("_") or name not in requests:
            raise AttributeError(f"{self.kind}.{name}")
        return lambda *a: self.client.request(self, name, *a)

    def __repr__(self):
        return f"{self.kind}#{self.number}"


class Client:
    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.connect(path)
        self.sock.settimeout(20)
        self.things = {1: Thing(self, 1, "wl_display")}
        self.next = 2
        self.free = []
        self.data = b""
        self.files = []
        self.seen = []  # (object, event, arguments)
        self.offered = {}
        self.registry = self.things[1].get_registry()
        self.sync()
        for thing, event, a in self.seen:
            if event == "global":
                self.offered[a[1]] = (a[0], a[2])
        for name in ("wl_compositor", "wl_shm", "wl_seat", "xdg_wm_base", "zxdg_decoration_manager_v1", "wl_output"):
            setattr(self, name, self.bind(name))
        self.sync()

    def bind(self, name, version=None):
        number, most = self.offered[name]
        return self.registry.bind(number, name, version or most, name)

    def make(self, kind):
        number = self.free.pop() if self.free else self.next
        if number == self.next:
            self.next += 1
        self.things[number] = Thing(self, number, kind)
        return self.things[number]

    def request(self, thing, name, *arguments):
        number, letters = REQUESTS[thing.kind][name]
        body, files, made, rest = b"", [], None, list(arguments)
        for letter in letters:
            if letter == "n":
                kind = rest.pop(0) if name == "bind" else MAKES.get(name) or (
                    "wl_pointer" if thing.kind == "wl_seat" else "wp_cursor_shape_device_v1")
                made = self.make(kind)
                body += struct.pack("=I", made.number)
                continue
            v = rest.pop(0)
            if letter == "h":
                files.append(v)
            elif letter == "s":
                text = v.encode() + b"\0"
                body += struct.pack("=I", len(text)) + text + b"\0" * (-len(text) % 4)
            elif letter == "o":
                body += struct.pack("=I", v.number if v else 0)
            elif letter == "f":
                body += struct.pack("=i", int(v * 256))
            else:
                body += struct.pack("=i" if letter == "i" else "=I", v)
        self.raw(thing.number, number, body, files)
        return made

    def raw(self, thing, number, body, files=()):
        message = struct.pack("=II", thing, (8 + len(body)) << 16 | number) + body
        ancillary = [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array("i", files))] if files else []
        self.sock.sendmsg([message], ancillary)

    def read(self):
        """What is there now, or the next that comes. False when the desktop has closed the connection."""
        try:
            data, ancillary, _, _ = self.sock.recvmsg(65536, socket.CMSG_SPACE(4 * 28))
        except ConnectionResetError:
            return False
        for level, kind, bytes_ in ancillary:
            if (level, kind) == (socket.SOL_SOCKET, socket.SCM_RIGHTS):
                files = array.array("i")
                files.frombytes(bytes_[:len(bytes_) - len(bytes_) % 4])
                self.files += files
        self.data += data
        while len(self.data) >= 8:
            number, word = struct.unpack_from("=II", self.data)
            size = word >> 16
            if len(self.data) < size:
                break
            self.event(self.things[number], word & 0xffff, self.data[8:size])
            self.data = self.data[size:]
        return bool(data)

    def event(self, thing, number, body):
        name, letters = EVENTS[thing.kind][number]
        at, arguments = 0, []
        for letter in letters:
            if letter == "h":
                arguments.append(self.files.pop(0))
                continue
            v, = struct.unpack_from("=i" if letter in "if" else "=I", body, at)
            at += 4
            if letter == "f":
                v /= 256
            elif letter in "sa":
                bytes_ = body[at:at + v]
                at += (v + 3) & ~3
                v = bytes_[:-1].decode() if letter == "s" else bytes_
            elif letter == "o":
                v = self.things.get(v)
            elif letter == "N":
                self.things[v] = Thing(self, v, "wl_data_offer")
                v = self.things[v]
            arguments.append(v)
        assert at == len(body), f"{thing}.{name}: {len(body)} bytes, {at} read"
        if name == "delete_id":
            self.free.append(arguments[0])
        elif name == "ping":
            thing.pong(arguments[0])
        self.seen.append((thing, name, arguments))

    def sync(self):
        """Waits until the desktop has done all that was asked; the events since are in `seen`."""
        done = self.things[1].sync()
        while not any(t is done for t, _, _ in self.seen):
            if not self.read():
                raise ConnectionError(self.error() or "the desktop closed the connection")

    def error(self):
        for thing, name, a in self.seen:
            if name == "error":
                return a
        return None

    def take(self, thing=None, name=None):
        """The events seen of an object and a name, taken out of the list."""
        found = [e for e in self.seen if (thing is None or e[0] is thing) and (name is None or e[1] == name)]
        self.seen = [e for e in self.seen if e not in found]
        return [e[2] for e in found]

    def close(self):
        self.sock.close()


class Picture:
    """A file of pixels, and one buffer that is all of it."""

    def __init__(self, client, w, h, color, form=1, scale=1):
        self.w, self.h, self.stride = w * scale, h * scale, w * scale * 4
        self.fd = os.memfd_create("picture")
        os.ftruncate(self.fd, self.stride * self.h)
        self.map = mmap.mmap(self.fd, self.stride * self.h)
        self.fill(0, 0, self.w, self.h, color)
        pool = client.wl_shm.create_pool(self.fd, self.stride * self.h)
        self.buffer = pool.create_buffer(0, self.w, self.h, self.stride, form)
        pool.destroy()

    def fill(self, x, y, w, h, color):
        row = struct.pack("=I", color) * w
        for k in range(y, y + h):
            self.map[k * self.stride + x * 4:k * self.stride + (x + w) * 4] = row


class Window:
    """A window of one colour, shown."""

    def __init__(self, client, w, h, color, title="A window", app="test", framed=True, parent=None):
        self.client, self.w, self.h, self.color = client, w, h, color
        self.surface = client.wl_compositor.create_surface()
        self.xdg = client.xdg_wm_base.get_xdg_surface(self.surface)
        self.top = self.xdg.get_toplevel()
        self.top.set_title(title)
        self.top.set_app_id(app)
        if parent:
            self.top.set_parent(parent.top)
        if framed:
            client.zxdg_decoration_manager_v1.get_toplevel_decoration(self.top)
        self.surface.commit()
        client.sync()
        self.answer()
        self.paint(w, h)

    def answer(self):
        """Acknowledges the last configure, and gives its size and states."""
        serials = self.client.take(self.xdg, "configure")
        told = self.client.take(self.top, "configure")
        if serials:
            self.xdg.ack_configure(serials[-1][0])
        if not told:
            return None
        w, h, states = told[-1]
        return w, h, {1: "maximized", 2: "full", 3: "resizing", 4: "front"}.keys() & set(array.array("I", states))

    def paint(self, w, h, color=None, form=1):
        self.w, self.h = w, h
        self.picture = Picture(self.client, w, h, self.color if color is None else color, form)
        self.surface.attach(self.picture.buffer, 0, 0)
        self.surface.damage_buffer(0, 0, w, h)
        self.surface.commit()
        self.client.sync()

    def follow(self):
        """Takes the size that the desktop asks for."""
        self.client.sync()
        told = self.answer()
        if told and told[0] and (told[0], told[1]) != (self.w, self.h):
            self.paint(told[0], told[1])
        return told
