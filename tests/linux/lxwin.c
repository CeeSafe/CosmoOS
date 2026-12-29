/*
 * lxwin.c - a Linux program with a window, as small as one can be (docs/desktop/testing.md): Wayland's messages, a
 * memfd that both ends map, the keyboard, and text copied and pasted. tests/boot/desktop_test.py starts it in the desktop.
 * Freestanding, raw system calls.
 *
 *   lxwin        a green window. C copies "from a Linux program"; V says what was copied; Q ends it.
 *
 * It says each thing on a line: "lxwin: shown", "lxwin: keys" when it gets the keyboard, "lxwin: copied",
 * "lxwin: pasted TEXT", "lxwin: FAIL …".
 */
#include "lxabi.h"

/* The objects, in the order in which they are made: a new one's number is the next. */
enum { DISPLAY = 1, REGISTRY, SYNC, COMPOSITOR, SHM, SHELL, SEAT, DATA, SURFACE, XDG, TOP, KEYBOARD, DEVICE, POOL, BUFFER, SOURCE };
#define W 240
#define H 160
#define GREEN 0x0000c04fu
static const char TEXT[] = "text/plain;charset=utf-8";
static const char WORDS[] = "from a Linux program";

static int g_fd = -1;
static uint32_t g_in[16384 / 4];
static size_t g_have;
static int g_files[8], g_nfiles;
static uint32_t g_offer, g_source = SOURCE;

/* What the compiler calls for an array's first values. */
void *memcpy(void *to, const void *from, size_t n);
void *memset(void *to, int c, size_t n);
void *memcpy(void *to, const void *from, size_t n)
{
    for (volatile char *t = to; n; n--)
        *t++ = *(const char *)from, from = (const char *)from + 1;
    return to;
}
void *memset(void *to, int c, size_t n)
{
    for (volatile char *t = to; n; n--)
        *t++ = (char)c;
    return to;
}

static size_t len(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

static int same(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

static void say(const char *what, const char *more, size_t n)
{
    char line[256] = "lxwin: ";
    size_t at = 7;
    for (const char *p = what; *p && at < 100; p++)
        line[at++] = *p;
    for (size_t i = 0; i < n && at < 250; i++)
        line[at++] = more[i];
    line[at++] = '\n';
    sc3(LX_write, 1, line, at);
}

static void need(int right, const char *what)
{
    if (right)
        return;
    say("FAIL ", what, len(what));
    lx_exit(1);
}

/* One request: `n` words after the header, and a file with it or -1. */
static void ask(uint32_t object, unsigned number, const uint32_t *words, unsigned n, int file)
{
    uint32_t m[64] = { object, (n + 2) * 4 << 16 | number };
    for (unsigned i = 0; i < n; i++)
        m[2 + i] = words[i];
    struct lx_iovec v = { .iov_base = (uint64_t)m, .iov_len = (n + 2) * 4 };
    struct { struct lx_cmsghdr h; int file; int pad; } with = { { sizeof(struct lx_cmsghdr) + 4, LX_SOL_SOCKET, LX_SCM_RIGHTS }, file, 0 };
    struct lx_msghdr h = { .msg_iov = (uint64_t)&v, .msg_iovlen = 1 };
    if (file >= 0) {
        h.msg_control = (uint64_t)&with;
        h.msg_controllen = sizeof(with);
    }
    need(sc3(LX_sendmsg, g_fd, &h, 0) == (long)v.iov_len, "a request was not taken");
}

/* A text as a message has it: its length with the zero, and whole words. */
static unsigned text(uint32_t *into, const char *s)
{
    size_t n = len(s) + 1;
    into[0] = (uint32_t)n;
    char *p = (char *)(into + 1);
    for (size_t i = 0; i < ((n + 3) & ~3ul); i++)
        p[i] = i < n ? s[i] : 0;
    return 1 + (unsigned)((n + 3) / 4);
}

/* The next event, whole at the start of g_in after the last one has gone. */
static uint32_t *event(void)
{
    static size_t last;
    for (size_t i = last; i < g_have; i++)
        ((char *)g_in)[i - last] = ((char *)g_in)[i];
    g_have -= last;
    last = 0;
    while (g_have < 8 || g_have < g_in[1] >> 16) {
        struct lx_iovec v = { .iov_base = (uint64_t)((char *)g_in + g_have), .iov_len = sizeof(g_in) - g_have };
        struct { struct lx_cmsghdr h; int files[4]; } with;
        struct lx_msghdr h = { .msg_iov = (uint64_t)&v, .msg_iovlen = 1, .msg_control = (uint64_t)&with, .msg_controllen = sizeof(with) };
        long n = sc3(LX_recvmsg, g_fd, &h, 0);
        need(n > 0, "the desktop has gone");
        g_have += (size_t)n;
        if (h.msg_controllen >= sizeof(with.h) + 4)
            for (size_t i = 0; i < (with.h.cmsg_len - sizeof(with.h)) / 4 && g_nfiles < 8; i++)
                g_files[g_nfiles++] = with.files[i];
    }
    last = g_in[1] >> 16;
    return g_in;
}

static int file(void)
{
    need(g_nfiles > 0, "a file did not come with its event");
    int f = g_files[0];
    for (int i = 1; i < g_nfiles; i++)
        g_files[i - 1] = g_files[i];
    g_nfiles--;
    return f;
}

static void copy(uint32_t serial)
{
    uint32_t w[16] = { g_source };
    ask(DATA, 0, w, 1, -1);
    ask(g_source, 0, w, text(w, TEXT), -1);
    ask(DEVICE, 1, (uint32_t[]) { g_source, serial }, 2, -1);
    g_source++;
    say("copied", "", 0);
}

static void paste(void)
{
    static char got[128];
    int p[2];
    need(g_offer != 0, "nothing was copied");
    need(sc2(LX_pipe2, p, 0) == 0, "no pipe");
    uint32_t w[16];
    ask(g_offer, 1, w, text(w, TEXT), p[1]);
    sc1(LX_close, p[1]);
    size_t n = 0;
    for (long k; n < sizeof(got) && (k = sc3(LX_read, p[0], got + n, sizeof(got) - n)) > 0;)
        n += (size_t)k;
    sc1(LX_close, p[0]);
    say("pasted ", got, n);
}

static void show(void)
{
    long f = sc2(LX_memfd_create, "lxwin", 1);
    need(f >= 0 && sc2(LX_ftruncate, f, W * H * 4) == 0, "no memory for the picture");
    uint32_t *dots = (uint32_t *)sc6(LX_mmap, 0, W * H * 4, 3, 1, f, 0);
    need((long)dots > 0, "the picture is not mapped");
    ask(SHM, 0, (uint32_t[]) { POOL, W * H * 4 }, 2, (int)f);
    ask(POOL, 0, (uint32_t[]) { BUFFER, 0, W, H, W * 4, 1 }, 6, -1);
    for (int i = 0; i < W * H; i++)
        dots[i] = GREEN; /* after the other end has its file: it is one memory */
    ask(SURFACE, 1, (uint32_t[]) { BUFFER, 0, 0 }, 3, -1);
    ask(SURFACE, 2, (uint32_t[]) { 0, 0, W, H }, 4, -1);
    ask(SURFACE, 6, 0, 0, -1);
    say("shown", "", 0);
}

static const struct { const char *name; uint32_t version; } g_wanted[] = {
    { "wl_compositor", 4 }, { "wl_shm", 1 }, { "xdg_wm_base", 1 }, { "wl_seat", 5 }, { "wl_data_device_manager", 3 },
};

int main(int argc, char **argv)
{
    /* $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY */
    struct { uint16_t family; char path[108]; } at = { 1, { 0 } };
    size_t n = 0;
    static const char *const names[] = { "XDG_RUNTIME_DIR=", "WAYLAND_DISPLAY=" };
    for (int k = 0; k < 2; k++)
        for (char **v = argv + argc + 1; *v; v++) {
            size_t i = 0;
            while (names[k][i] && (*v)[i] == names[k][i])
                i++;
            if (names[k][i])
                continue;
            if (k)
                at.path[n++] = '/';
            for (; (*v)[i] && n < 100; i++)
                at.path[n++] = (*v)[i];
        }
    g_fd = (int)sc3(LX_socket, 1, 1, 0);
    need(g_fd >= 0 && sc3(LX_connect, g_fd, &at, 2 + n + 1) == 0, "no desktop at $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY");
    ask(DISPLAY, 1, (uint32_t[]) { REGISTRY }, 1, -1);
    ask(DISPLAY, 0, (uint32_t[]) { SYNC }, 1, -1);
    uint32_t *e, there[5] = { 0 };
    while ((e = event())[0] != SYNC)
        for (int i = 0; i < 5; i++)
            if (e[0] == REGISTRY && (e[1] & 0xffff) == 0 && same((char *)&e[4], g_wanted[i].name))
                there[i] = e[2];
    for (unsigned i = 0; i < 5; i++) {
        uint32_t w[24] = { there[i] };
        unsigned k = 1 + text(w + 1, g_wanted[i].name);
        w[k++] = g_wanted[i].version;
        w[k++] = COMPOSITOR + i;
        ask(REGISTRY, 0, w, k, -1);
    }
    ask(COMPOSITOR, 0, (uint32_t[]) { SURFACE }, 1, -1);
    ask(SHELL, 2, (uint32_t[]) { XDG, SURFACE }, 2, -1);
    ask(XDG, 1, (uint32_t[]) { TOP }, 1, -1);
    uint32_t w[16];
    ask(TOP, 2, w, text(w, "A Linux window"), -1);
    ask(TOP, 3, w, text(w, "lxwin"), -1);
    ask(SEAT, 1, (uint32_t[]) { KEYBOARD }, 1, -1);
    ask(DATA, 1, (uint32_t[]) { DEVICE, SEAT }, 2, -1);
    ask(SURFACE, 6, 0, 0, -1);
    int shown = 0;
    for (;;) {
        e = event();
        unsigned number = e[1] & 0xffff;
        if (e[0] == DISPLAY && number == 0)
            need(0, (char *)&e[5]);
        if (e[0] == SHELL)
            ask(SHELL, 3, &e[2], 1, -1); /* ping */
        if (e[0] == XDG) {
            ask(XDG, 4, &e[2], 1, -1);
            if (!shown++)
                show();
        }
        if (e[0] == TOP && number == 1)
            return 0;
        if (e[0] == KEYBOARD && number == 0)
            sc1(LX_close, file()); /* the keymap */
        if (e[0] == KEYBOARD && number == 1)
            say("keys", "", 0);
        if (e[0] == KEYBOARD && number == 3 && e[5] == 1) {
            uint32_t serial = e[2], key = e[4];
            if (key == 46)
                copy(serial);
            if (key == 47)
                paste();
            if (key == 16)
                return 0;
        }
        if (e[0] == DEVICE && number == 5)
            g_offer = e[2];
        if (e[0] >= SOURCE && e[0] < g_source && number == 1) {
            int f = file();
            sc3(LX_write, f, WORDS, sizeof(WORDS) - 1);
            sc1(LX_close, f);
        }
    }
}
