/*
 * lxlow.c - A program below 4 MiB (docs/compat/linux/testing.md): linux.mk
 * links it at 2 MiB, where lld puts one that is not position-independent.
 * Freestanding, and passes on Linux too.
 *   runs      its text, data and zeroed memory are there
 *   lowest    memory at 64 KiB, the first address a program may have
 */

#include "lxabi.h"

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxlow: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

static volatile int g_word = 41;
static char g_zero[70000];

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    int zeroes = 1;
    for (int i = 0; i < (int)sizeof(g_zero); i++)
        zeroes &= g_zero[i] == 0;
    g_word++;
    CHECK((uintptr_t)&main < 0x400000 && (uintptr_t)&main >= 0x200000);
    CHECK((uintptr_t)&g_word < 0x400000 && g_word == 42 && zeroes);
    /* The kernel takes and fills a buffer down there. */
    int32_t p[2];
    CHECK(sc2(LX_pipe2, p, 0) == 0 && sc3(LX_write, p[1], argv[0], 5) == 5);
    CHECK(sc3(LX_read, p[0], g_zero, 5) == 5 && g_zero[4] == argv[0][4]);
    if (!g_failed)
        lx_part_ok("lxlow", "runs");

    char *low = (char *)0x10000;
    CHECK(sc6(LX_mmap, low, 8192, 3, 0x32 /* PRIVATE | FIXED | ANONYMOUS */, -1, 0) == (long)(uintptr_t)low);
    if (!g_failed) {
        __asm__("" : "+r"(low));
        low[0] = 1;
        low[8191] = 2;
        CHECK(low[0] == 1 && sc2(LX_munmap, low, 8192) == 0);
        CHECK(sc3(LX_write, p[1], low, 1) == -14);
    }
    if (!g_failed)
        lx_part_ok("lxlow", "lowest");
    lx_puts(g_failed ? "lxlow: FAIL\n" : "lxlow: ok\n");
    return g_failed;
}
