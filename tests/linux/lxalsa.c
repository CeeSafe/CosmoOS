/*
 * lxalsa.c - Sound as today's Linux programs ask for it: ALSA's requests on /dev/snd (docs/drivers/audio/design.md,
 * "ALSA"), in the order in which alsa-lib makes them. Not in rc.linux: it needs a sound card, and the machine that has
 * one says so (tests/boot/sound_test.py). Freestanding; the tables are <sound/asound.h>'s, written out.
 *   card    what the control device says of the card
 *   refine  what the card can be set to: narrowed until one setting is left
 *   play    2500 Hz for half a second, 44100 Hz stereo, by writes that wait; then DRAIN. The test listens
 *   volume  the same at half the volume, 3000 Hz, by writes that do not wait and a poll between them
 *   memory  1750 Hz, whose frames it writes into the device's memory, as alsa-lib's conversions do
 *   late    a program that writes too little is told so, and goes on after PREPARE
 */

#include "lxabi.h"

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxalsa: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

enum { E_AGAIN = 11, E_BUSY = 16, E_INVAL = 22, E_PIPE = 32, E_BADFD = 77 };
enum { RDWR = 2, NONBLOCK = 04000, OUT = 4, ERR = 8 };
#ifdef __x86_64__
enum { NR_close_ = 3, NR_ioctl_ = 16, NR_ppoll_ = 271, NR_nanosleep_ = 35, NR_mmap_ = 9 };
#else
enum { NR_close_ = 57, NR_ioctl_ = 29, NR_ppoll_ = 73, NR_nanosleep_ = 101, NR_mmap_ = 222 };
#endif

#define PVERSION 0x80044100u
#define HW_REFINE 0xc2604110u
#define HW_PARAMS 0xc2604111u
#define SW_PARAMS 0xc0884113u
#define STATUS 0x80984120u
#define DELAY 0x80084121u
#define SYNC_PTR 0xc0884123u
#define PREPARE 0x4140u
#define START 0x4142u
#define DRAIN 0x4144u
#define WRITEI 0x40184150u
#define CARD_INFO 0x81785501u
#define ELEM_WRITE 0xc4c85513u
#define PCM_NEXT 0x80045530u
enum { SETUP = 1, PREPARED = 2, RUNNING = 3, XRUN = 4 };
enum { FORMAT = 1, CHANNELS = 10, RATE = 11, PERIOD_TIME = 12, PERIOD_SIZE = 13, BUFFER_TIME = 16, BUFFER_SIZE = 17, TICK_TIME = 19 };

struct sw { int mode; unsigned step, sleep, pad; unsigned long avail_min, align, start, stop, silence, size, boundary;
            unsigned proto, type; char rest[56]; };

static unsigned g_table[152];
static unsigned *range(int p) { return &g_table[65 + 3 * (p - 8)]; }
static long ask(long fd, unsigned req, void *arg) { return sc3(NR_ioctl_, fd, req, arg); }
static long pcm(long flags) { return sc4(LX_openat, -100, "/dev/snd/pcmC0D0p", RDWR | flags, 0); }

static void any(void)
{
    for (int i = 0; i < 152; i++)
        g_table[i] = i >= 1 && i <= 24 ? ~0u : 0;
    for (int p = 8; p <= TICK_TIME; p++)
        range(p)[1] = ~0u;
}

/* The parameter at `v` or the nearest above that there is, as alsa-lib's _near does it: the least is raised to it. */
static long near(long fd, int p, unsigned v)
{
    range(p)[0] = v;
    range(p)[2] = 0;
    long rc = ask(fd, HW_REFINE, g_table);
    if (rc == 0) {
        unsigned got = range(p)[0], open = range(p)[2] & 1;
        range(p)[1] = got + (int)open;
        rc = ask(fd, HW_REFINE, g_table);
    }
    return rc;
}

/* 16 bits, stereo, at 44100 Hz, a buffer of a quarter of a second or so in periods of a quarter of that. */
static void set_up(long fd, unsigned access)
{
    any();
    CHECK(ask(fd, HW_REFINE, g_table) == 0 && range(CHANNELS)[0] == 1 && range(CHANNELS)[1] == 2 && range(RATE)[0] <= 44100);
    CHECK((g_table[9] & 6) == 6 && g_table[1] == 9);
    g_table[1] = access;
    g_table[9] = 4;
    range(CHANNELS)[0] = 2;
    CHECK(near(fd, RATE, 44100) == 0 && range(RATE)[0] == 44100 && range(RATE)[1] == 44100);
    CHECK(near(fd, PERIOD_TIME, 60000) == 0 && near(fd, BUFFER_TIME, 250000) == 0);
    CHECK(ask(fd, HW_PARAMS, g_table) == 0 && range(BUFFER_SIZE)[0] == range(BUFFER_SIZE)[1]);
    CHECK(range(BUFFER_SIZE)[0] >= 11025 && range(PERIOD_SIZE)[0] >= 2646 && range(BUFFER_SIZE)[0] % range(PERIOD_SIZE)[0] == 0);
    struct sw s = { .step = 1, .avail_min = range(PERIOD_SIZE)[0], .align = 1, .start = range(BUFFER_SIZE)[0] / 2,
                    .stop = range(BUFFER_SIZE)[0], .proto = 0x2000f, .type = 1 };
    CHECK(ask(fd, SW_PARAMS, &s) == 0 && s.boundary > s.stop && ask(fd, PREPARE, 0) == 0);
}

/* A sine without a library: a point that turns round a circle by a small angle each time. */
static short g_tone[2 * 22050];
static void tone(int hz)
{
    double x = 12000, y = 0, w = 6.283185307179586 * hz / 44100, s = w, c = 1, t = w;
    for (int i = 2; i < 24; i += 2)     /* sin(w) and cos(w) by their series */
        t *= -w * w / (i * (i + 1)), s += t;
    t = 1;
    for (int i = 1; i < 24; i += 2)
        t *= -w * w / (i * (i + 1)), c += t;
    for (int i = 0; i < 22050; i++) {
        g_tone[2 * i] = g_tone[2 * i + 1] = (short)y;
        double nx = x * c - y * s;
        y = x * s + y * c;
        x = nx;
    }
}

struct xfer { long result; const short *buf; unsigned long frames; };
static int state(long fd)
{
    static int s[38];
    return ask(fd, STATUS, s) == 0 ? s[0] : -1;
}

static void card(void)
{
    static char info[376];
    int dev = -1, v = 0;
    long c = sc4(LX_openat, -100, "/dev/snd/controlC0", RDWR, 0);
    CHECK(c >= 0 && ask(c, CARD_INFO, info) == 0 && info[40] == 'C');
    CHECK(ask(c, PCM_NEXT, &dev) == 0 && dev == 0 && ask(c, PCM_NEXT, &dev) == 0 && dev == -1);
    sc1(NR_close_, c);
    long fd = pcm(NONBLOCK);
    CHECK(fd >= 0 && ask(fd, PVERSION, &v) == 0 && v >> 16 == 2);
    long more[8], n = 0;       /* eight programs at once */
    while (n < 8 && (more[n] = pcm(NONBLOCK)) >= 0)
        n++;
    CHECK(n == 7 && more[7] == -E_BUSY);
    while (n > 0)
        sc1(NR_close_, more[--n]);
    CHECK(ask(fd, PREPARE, 0) == -E_BADFD);
    sc1(NR_close_, fd);
    if (!g_failed)
        lx_part_ok("lxalsa", "card");
}

static void play(void)
{
    long fd = pcm(0);
    tone(2500);
    set_up(fd, 8);
    if (!g_failed)
        lx_part_ok("lxalsa", "refine");
    struct xfer x = { -1, g_tone, 1000 };
    CHECK(ask(fd, WRITEI, &x) == 0 && x.result == 1000 && state(fd) == PREPARED);
    x = (struct xfer){ -1, g_tone + 2000, 21050 };
    CHECK(ask(fd, WRITEI, &x) == 0 && x.result == 21050 && state(fd) == RUNNING);
    long waits = 0;
    CHECK(ask(fd, DELAY, &waits) == 0 && waits > 0 && waits <= (long)range(BUFFER_SIZE)[0]);
    CHECK(ask(fd, DRAIN, 0) == 0 && state(fd) == SETUP);
    sc1(NR_close_, fd);
    if (!g_failed)
        lx_part_ok("lxalsa", "play");
}

/* The master volume, 0 to 100: 1 when that changed it. */
static long loud(long v)
{
    static struct { unsigned numid; char id[60]; unsigned indirect, pad; long v[144]; } e;
    long c = sc4(LX_openat, -100, "/dev/snd/controlC0", RDWR, 0);
    e.numid = 1;
    e.v[0] = v;
    long rc = ask(c, ELEM_WRITE, &e);
    sc1(NR_close_, c);
    return rc;
}

static void volume(void)
{
    CHECK(loud(50) == 1 && loud(50) == 0);
    long fd = pcm(NONBLOCK);
    tone(3000);
    set_up(fd, 8);
    unsigned long done = 0;
    int waited = 0;
    while (done < 22050 && !g_failed) {
        struct xfer x = { -1, g_tone + 2 * done, 22050 - done };
        long rc = ask(fd, WRITEI, &x);
        if (rc == -E_AGAIN) {
            struct { int fd; short want, got; } p = { (int)fd, OUT, 0 };
            CHECK(sc5(NR_ppoll_, &p, 1, 0, 0, 0) == 1 && p.got == OUT);
            waited++;
            continue;
        }
        CHECK(rc == 0 && x.result > 0);
        done += (unsigned long)x.result;
    }
    CHECK(waited > 0);
    CHECK(ask(fd, DRAIN, 0) == -E_AGAIN);
    long tenth[2] = { 0, 100000000 };
    for (int i = 0; i < 100 && state(fd) != SETUP; i++)
        sc2(NR_nanosleep_, tenth, 0);
    CHECK(state(fd) == SETUP);
    sc1(NR_close_, fd);
    CHECK(loud(100) == 1);
    if (!g_failed)
        lx_part_ok("lxalsa", "volume");
}

static void memory(void)
{
    long fd = pcm(0);
    tone(1750);
    CHECK(sc6(NR_mmap_, 0, 4096, 3, 1, fd, 0) == -E_BADFD);
    set_up(fd, 1);
    unsigned size = range(BUFFER_SIZE)[0], bytes = (4 * size + 4095) & ~4095u;
    CHECK(sc6(NR_mmap_, 0, bytes + 4096, 3, 1, fd, 0) == -E_INVAL && sc6(NR_mmap_, 0, 4096, 1, 1, fd, 0x80000000) < 0);
    int *ring = (int *)sc6(NR_mmap_, 0, bytes, 3, 1, fd, 0);
    CHECK((long)ring > 0);
    static struct { unsigned flags, pad; int state, pad2; unsigned long hw; char rest[48]; unsigned long appl, avail_min, more[6]; } s;
    unsigned long done = 0;
    for (int i = 0; i < 1000 && done < 22050 && !g_failed; i++) {
        s.flags = 0;
        s.appl = done;
        s.avail_min = 1024;
        CHECK(ask(fd, SYNC_PTR, &s) == 0 && s.appl == done && (s.state == PREPARED || s.state == RUNNING));
        unsigned long some = size - (done - s.hw);
        for (; some > 0 && done < 22050; some--, done++)
            ring[done % size] = ((int *)g_tone)[done];
        s.appl = done;
        CHECK(ask(fd, SYNC_PTR, &s) == 0 && s.appl == done);
        if (s.state == PREPARED)
            CHECK(ask(fd, START, 0) == 0);
        struct { int fd; short want, got; } p = { (int)fd, OUT, 0 };
        CHECK(sc5(NR_ppoll_, &p, 1, 0, 0, 0) == 1 && p.got == OUT);
    }
    CHECK(done == 22050 && ask(fd, DRAIN, 0) == 0 && state(fd) == SETUP);
    sc1(NR_close_, fd);
    ring[0] = 1;        /* it stays the program's */
    if (!g_failed)
        lx_part_ok("lxalsa", "memory");
}

static void late(void)
{
    static const short silence[2 * 4096];
    long fd = pcm(0);
    set_up(fd, 8);
    struct xfer x = { -1, silence, 4096 };
    CHECK(ask(fd, WRITEI, &x) == 0 && ask(fd, START, 0) == 0);
    struct { int fd; short want, got; } p = { (int)fd, OUT, 0 };
    long tenth[2] = { 0, 100000000 };
    for (int i = 0; i < 100 && state(fd) == RUNNING; i++)
        sc2(NR_nanosleep_, tenth, 0);
    CHECK(state(fd) == XRUN && sc5(NR_ppoll_, &p, 1, 0, 0, 0) == 1 && (p.got & ERR));
    CHECK(ask(fd, WRITEI, &x) == -E_PIPE && ask(fd, PREPARE, 0) == 0 && ask(fd, WRITEI, &x) == 0 && state(fd) == PREPARED);
    sc1(NR_close_, fd);
    if (!g_failed)
        lx_part_ok("lxalsa", "late");
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    card();
    if (!g_failed)
        play();
    if (!g_failed)
        volume();
    if (!g_failed)
        memory();
    if (!g_failed)
        late();
    if (!g_failed)
        lx_puts("lxalsa: ok\n");
    return g_failed;
}
