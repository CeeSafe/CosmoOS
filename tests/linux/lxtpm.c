/*
 * lxtpm.c - The TPM 2.0 through /dev/tpm0 (docs/drivers/acpi/testing.md, "test-tpm"). Not in rc.linux: it needs a
 * chip, and the machine that has one says so (tests/boot/tpm_test.py). Freestanding, and passes on Linux too, as root.
 *   once      one program has the chip at a time, and only one that may
 *   wrong     a command cut short, too long, or with a length that is not its own
 *   pieces    an answer read in two pieces, then nothing; the next command waits until it is read
 *   extend    register 16 before, what it was extended with, and after: the test sums it
 *   hash      1024 bytes hashed by the chip: a command of many bursts; the test sums it
 */

#include "lxabi.h"

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxtpm: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static const char dev[] = "/dev/tpm0";
static uint8_t g_cmd[4200], g_out[4200];

static long open_it(void)
{
    return sc4(LX_openat, -100, dev, 2, 0);
}

static void hex(const char *what, const uint8_t *b, int n)
{
    static char line[80];
    for (int i = 0; i < n; i++) {
        line[2 * i] = "0123456789abcdef"[b[i] >> 4];
        line[2 * i + 1] = "0123456789abcdef"[b[i] & 15];
    }
    line[2 * n] = 0;
    lx_puts(what);
    lx_puts(line);
    lx_puts("\n");
}

static uint32_t be32(const uint8_t *b)
{
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

/* Sends `n` bytes and gives the answer's length, when the chip said 0 for no error. */
static long ask(long fd, const uint8_t *cmd, long n)
{
    if (sc3(LX_write, fd, cmd, n) != n)
        return -1;
    long got = sc3(LX_read, fd, g_out, sizeof(g_out));
    return got >= 10 && be32(g_out + 2) == (uint32_t)got && be32(g_out + 6) == 0 ? got : -2;
}

/* TPM2_PCR_Read of the SHA-256 register 16: its 32 bytes are the answer's last. */
static int read16(long fd, uint8_t *to)
{
    static const uint8_t cmd[20] = { 0x80, 1, 0, 0, 0, 20, 0, 0, 1, 0x7e, 0, 0, 0, 1, 0, 0x0b, 3, 0, 0, 1 };
    long n = ask(fd, cmd, sizeof(cmd));
    if (n != 10 + 4 + 10 + 4 + 2 + 32)
        return 0;
    for (int i = 0; i < 32; i++)
        to[i] = g_out[n - 32 + i];
    return 1;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    long fd = open_it();
    CHECK(fd >= 0);
    CHECK(open_it() == -16 /* EBUSY */);
    CHECK(sc1(LX_close, fd) == 0);
    long child = sc5(LX_clone, 17, 0, 0, 0, 0);
    if (child == 0) {
        if (sc1(LX_setuid, 1000) != 0)
            lx_exit(1);
        lx_exit(open_it() == -13 /* EACCES */ ? 0 : 2);
    }
    int status = -1;
    CHECK(sc4(LX_wait4, child, &status, 0, 0) == child && status == 0);
    fd = open_it();
    CHECK(fd >= 0);
    if (g_failed)
        return 1;
    lx_part_ok("lxtpm", "once");

    /* TPM2_GetRandom, 16 bytes. */
    static uint8_t rnd[12] = { 0x80, 1, 0, 0, 0, 12, 0, 0, 1, 0x7b, 0, 16 };
    CHECK(sc3(LX_write, fd, rnd, 9) == -22);
    CHECK(sc3(LX_write, fd, rnd, 11) == -22);   /* it says 12 */
    CHECK(sc3(LX_write, fd, g_cmd, sizeof(g_cmd)) == -7 /* E2BIG */);
    CHECK(sc3(LX_read, fd, g_out, sizeof(g_out)) == 0);
    static const uint8_t none[10] = { 0x80, 1, 0, 0, 0, 10, 0, 0, 0xff, 0xff };
    CHECK(sc3(LX_write, fd, none, 10) == 10);   /* no such command: the chip answers, and says so */
    CHECK(sc3(LX_read, fd, g_out, sizeof(g_out)) == 10 && be32(g_out + 6) != 0);
    if (!g_failed)
        lx_part_ok("lxtpm", "wrong");

    CHECK(sc3(LX_write, fd, rnd, 12) == 12);
    CHECK(sc3(LX_write, fd, rnd, 12) == -16 /* EBUSY: the first one's answer is there */);
    CHECK(sc3(LX_read, fd, g_out, 10) == 10 && be32(g_out + 2) == 28 && be32(g_out + 6) == 0);
    CHECK(sc3(LX_read, fd, g_out + 10, 100) == 18 && g_out[10] == 0 && g_out[11] == 16);
    CHECK(sc3(LX_read, fd, g_out, 100) == 0);
    int alike = 0;
    for (int i = 0; i < 200; i++) {
        long n = ask(fd, rnd, 12);
        CHECK(n == 28);
        alike += n == 28 && be32(g_out + 12) == be32(g_out + 16) && be32(g_out + 20) == be32(g_out + 24);
    }
    CHECK(alike == 0);
    if (!g_failed)
        lx_part_ok("lxtpm", "pieces");

    /* TPM2_PCR_Extend of register 16, which is there to be tried out: with the empty password. */
    static uint8_t ext[65] = { 0x80, 2, 0, 0, 0, 65, 0, 0, 1, 0x82, 0, 0, 0, 16, 0, 0, 0, 9, 0x40, 0, 0, 9, 0, 0, 0, 0, 0,
                               0, 0, 0, 1, 0, 0x0b };
    uint8_t reg[32];
    for (int i = 0; i < 32; i++)
        ext[33 + i] = (uint8_t)(i * 7 + 3);
    CHECK(read16(fd, reg));
    hex("lxtpm: before ", reg, 32);
    hex("lxtpm: with ", ext + 33, 32);
    CHECK(ask(fd, ext, sizeof(ext)) > 0);
    CHECK(read16(fd, reg));
    hex("lxtpm: after ", reg, 32);

    /* TPM2_Hash of 1024 bytes, SHA-256, for no hierarchy. */
    long n = 0;
    static const uint8_t head[12] = { 0x80, 1, 0, 0, 4, 18, 0, 0, 1, 0x7d, 4, 0 };
    static const uint8_t tail[6] = { 0, 0x0b, 0x40, 0, 0, 7 };
    for (int i = 0; i < 12; i++)
        g_cmd[n++] = head[i];
    for (int i = 0; i < 1024; i++)
        g_cmd[n++] = (uint8_t)(i * 11 + (i >> 8));
    for (int i = 0; i < 6; i++)
        g_cmd[n++] = tail[i];
    CHECK(ask(fd, g_cmd, n) > 44);
    hex("lxtpm: hash ", g_out + 12, 32);
    CHECK(sc1(LX_close, fd) == 0);
    lx_puts(g_failed ? "lxtpm: FAIL\n" : "lxtpm: ok\n");
    return g_failed;
}
