/*
 * lxdsp.c - Sound by the Open Sound System's requests on /dev/dsp (docs/drivers/audio/design.md). Not in rc.linux: it
 * needs a sound card, and the machine that has one says so (tests/boot/sound_test.py). Freestanding.
 *   requests  what each request answers, and what the device refuses
 *   play      2000 Hz for half a second, 24000 Hz mono, by writes that do not wait and a poll between them; the test
 *             listens
 *   reset     what waits to be played is dropped at once
 */

#include "lxabi.h"

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxdsp: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

enum { E_AGAIN = 11, E_INVAL = 22, E_NOTTY = 25, E_FAULT = 14 };
enum { WRONLY = 1, NONBLOCK = 04000, OUT = 4 };
#ifdef __x86_64__
enum { NR_write_ = 1, NR_read_ = 0, NR_close_ = 3, NR_ioctl_ = 16, NR_ppoll_ = 271, NR_gettime_ = 228 };
#else
enum { NR_write_ = 64, NR_read_ = 63, NR_close_ = 57, NR_ioctl_ = 29, NR_ppoll_ = 73, NR_gettime_ = 113 };
#endif

/* <linux/soundcard.h>'s numbers, written out: the header is not at hand. */
#define DSP_RESET 0x5000u
#define DSP_SYNC 0x5001u
#define DSP_SPEED 0xc0045002u
#define DSP_STEREO 0xc0045003u
#define DSP_GETBLKSIZE 0xc0045004u
#define DSP_SETFMT 0xc0045005u
#define DSP_CHANNELS 0xc0045006u
#define DSP_SETFRAGMENT 0xc004500au
#define DSP_GETFMTS 0x8004500bu
#define DSP_GETOSPACE 0x8010500cu
#define DSP_GETODELAY 0x80045017u
#define DSP_NO_SUCH 0xc0045063u
#define OSS_GETVERSION 0x80044d76u
enum { FMT_MU_LAW = 1, FMT_U8 = 8, FMT_S16_LE = 16 };

static long open_it(int flags)
{
    return sc4(LX_openat, -100, "/dev/dsp", flags, 0);
}

/* The request with `v`: what it came to, or the error. */
static int ask(long fd, unsigned req, int v)
{
    long rc = sc3(NR_ioctl_, fd, req, &v);
    return rc < 0 ? (int)rc : v;
}

static long ms(void)
{
    static long ts[2];
    sc2(NR_gettime_, 1, ts);
    return ts[0] * 1000 + ts[1] / 1000000;
}

static void requests(void)
{
    static int info[4];
    static char byte;
    long fd = open_it(WRONLY);
    CHECK(fd >= 0);
    long other = open_it(WRONLY);
    CHECK(other >= 0 && sc1(NR_close_, other) == 0);
    CHECK(ask(fd, OSS_GETVERSION, 0) >= 0x030000);
    CHECK(ask(fd, DSP_GETFMTS, 0) == (FMT_U8 | FMT_S16_LE));
    CHECK(ask(fd, DSP_SETFMT, 0) == FMT_S16_LE);          /* asks */
    CHECK(ask(fd, DSP_SETFMT, FMT_U8) == FMT_U8);
    CHECK(ask(fd, DSP_SETFMT, FMT_MU_LAW) == FMT_S16_LE); /* not to be had: what is */
    CHECK(ask(fd, DSP_CHANNELS, 1) == 1);
    CHECK(ask(fd, DSP_CHANNELS, 6) == 2);
    CHECK(ask(fd, DSP_STEREO, 0) == 0);
    CHECK(ask(fd, DSP_SPEED, 100) == 4000);
    CHECK(ask(fd, DSP_SPEED, 1000000) == 192000);
    CHECK(ask(fd, DSP_SPEED, 24000) == 24000);
    CHECK(ask(fd, DSP_SETFRAGMENT, 0x7fff000c) >= 0);
    int block = ask(fd, DSP_GETBLKSIZE, 0);
    CHECK(block == 1024);   /* 4096 bytes of the card's 48000 Hz stereo, at 24000 Hz mono */
    CHECK(sc3(NR_ioctl_, fd, DSP_GETOSPACE, info) == 0);
    CHECK(info[2] == block && info[0] == info[1] && info[3] == info[0] * info[2] && info[0] >= 2);
    CHECK(ask(fd, DSP_GETODELAY, 0) == 0);
    CHECK(ask(fd, DSP_NO_SUCH, 0) == -E_NOTTY);
    CHECK(sc3(NR_ioctl_, fd, DSP_SPEED, 8) == -E_FAULT);
    CHECK(sc3(NR_read_, fd, &byte, 1) < 0);
    CHECK(sc1(NR_close_, fd) == 0);
}

/* 12000 sin(2 pi i / 12): 2000 Hz at 24000. */
static const int16_t WAVE[12] = { 0, 6000, 10392, 12000, 10392, 6000, 0, -6000, -10392, -12000, -10392, -6000 };
static int16_t g_sound[12000];

static void play(void)
{
    static struct { int fd; short events, revents; } pfd;
    static long second[2] = { 1, 0 };
    for (int i = 0; i < 12000; i++)
        g_sound[i] = WAVE[i % 12];
    long fd = open_it(WRONLY | NONBLOCK);
    CHECK(fd >= 0);
    CHECK(ask(fd, DSP_CHANNELS, 1) == 1 && ask(fd, DSP_SETFMT, FMT_S16_LE) == FMT_S16_LE);
    CHECK(ask(fd, DSP_SPEED, 24000) == 24000);
    long t0 = ms();
    int full = 0;
    size_t done = 0;
    while (done < sizeof(g_sound) && ms() - t0 < 10000) {
        long n = sc3(NR_write_, fd, (const char *)g_sound + done, sizeof(g_sound) - done);
        if (n == -E_AGAIN) {
            full++;
            pfd.fd = (int)fd;
            pfd.events = OUT;
            CHECK(sc5(NR_ppoll_, &pfd, 1, second, 0, 0) == 1 && (pfd.revents & OUT));
            continue;
        }
        if (n <= 0) {
            CHECK(!"a write");
            break;
        }
        done += (size_t)n;
    }
    CHECK(done == sizeof(g_sound));
    CHECK(full > 0);            /* half a second is more than the card's ring holds */
    int waits = ask(fd, DSP_GETODELAY, 0);
    CHECK(waits > 0 && waits <= (int)sizeof(g_sound));
    CHECK(sc3(NR_ioctl_, fd, DSP_SYNC, 0) == 0);
    CHECK(ask(fd, DSP_GETODELAY, 0) == 0);
    CHECK(ms() - t0 >= 450);    /* played, not only taken */
    CHECK(sc1(NR_close_, fd) == 0);
}

static void reset(void)
{
    for (int i = 0; i < 12000; i++)
        g_sound[i] = 0;
    long fd = open_it(WRONLY);
    CHECK(fd >= 0);
    CHECK(ask(fd, DSP_SPEED, 48000) == 48000);
    CHECK(sc3(NR_write_, fd, g_sound, sizeof(g_sound)) == (long)sizeof(g_sound));
    CHECK(ask(fd, DSP_GETODELAY, 0) > 0);
    CHECK(sc3(NR_ioctl_, fd, DSP_RESET, 0) == 0);
    CHECK(ask(fd, DSP_GETODELAY, 0) == 0);
    CHECK(sc1(NR_close_, fd) == 0);
}

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed)
        lx_part_ok("lxdsp", name);
    g_failed |= before;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    part("requests", requests);
    part("play", play);
    part("reset", reset);
    return g_failed;
}
