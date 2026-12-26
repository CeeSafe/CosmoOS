/*
 * test_string.c - the kernel's memcpy, memmove and memset (kernel/core/string.c, MEM-17) on the host, against loops of
 * single bytes: every length to 72 at every alignment of both ends, moves over every distance to 24 both ways, and
 * long ones at random. Twice, as host.mk builds it: `w_` as for x86-64, and `a_` as for AArch64, where a word is
 * moved only between ends that are aligned alike.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "harness.h"

#define OF(p)                                                                                                          \
    void *p##memcpy(void *dst, const void *src, size_t n);                                                             \
    void *p##memmove(void *dst, const void *src, size_t n);                                                            \
    void *p##memset(void *dst, int c, size_t n);
OF(w_)
OF(a_)

struct set {
    void *(*copy)(void *, const void *, size_t);
    void *(*move)(void *, const void *, size_t);
    void *(*fill)(void *, int, size_t);
};
static const struct set g_sets[] = { { w_memcpy, w_memmove, w_memset }, { a_memcpy, a_memmove, a_memset } };

enum { SPAN = 9000 };
static _Alignas(64) uint8_t g_from[SPAN], g_got[SPAN], g_want[SPAN];
static uint64_t g_rng = 88172645463325252ull;

static uint32_t rnd(uint32_t n)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 32) % n;
}

static void fresh(size_t n)
{
    for (size_t i = 0; i < n; i++) {
        g_from[i] = (uint8_t)rnd(256);
        g_got[i] = g_want[i] = (uint8_t)rnd(256);
    }
}

/* One of each: what is between is right, what is around it is untouched, and the answer is `dst`. */
static void copy_one(const struct set *f, size_t d, size_t s, size_t n, size_t span)
{
    for (size_t i = 0; i < n; i++)
        g_want[d + i] = g_from[s + i];
    EXPECT(f->copy(g_got + d, g_from + s, n) == g_got + d && memcmp(g_got, g_want, span) == 0);
}

static void fill_one(const struct set *f, size_t d, int c, size_t n, size_t span)
{
    for (size_t i = 0; i < n; i++)
        g_want[d + i] = (uint8_t)c;
    EXPECT(f->fill(g_got + d, c, n) == g_got + d && memcmp(g_got, g_want, span) == 0);
}

static void move_one(const struct set *f, size_t d, size_t s, size_t n, size_t span)
{
    static uint8_t held[SPAN];
    for (size_t i = 0; i < n; i++)
        held[i] = g_want[s + i];
    for (size_t i = 0; i < n; i++)
        g_want[d + i] = held[i];
    EXPECT(f->move(g_got + d, g_got + s, n) == g_got + d && memcmp(g_got, g_want, span) == 0);
}

static void test_short(void)
{
    for (unsigned k = 0; k < 2; k++)
        for (size_t n = 0; n <= 72; n++)
            for (size_t d = 8; d < 16; d++) {
                fresh(112);
                fill_one(&g_sets[k], d, (int)rnd(1024) - 512, n, 112);   /* only the low byte counts */
                for (size_t s = 8; s < 16; s++)
                    copy_one(&g_sets[k], d, s, n, 112);
            }
}

static void test_overlaps(void)
{
    for (unsigned k = 0; k < 2; k++)
        for (size_t n = 0; n <= 72; n++)
            for (size_t s = 32; s < 40; s++) {
                fresh(144);
                for (size_t d = s - 24; d <= s + 24; d++)
                    move_one(&g_sets[k], d, s, n, 144);
            }
}

static void test_long(void)
{
    for (unsigned i = 0; i < 3000; i++) {
        const struct set *f = &g_sets[i % 2];
        size_t n = rnd(4200), d = rnd(4500), s = rnd(4500);
        if (i % 100 < 2)
            fresh(SPAN);
        copy_one(f, d, s, n, SPAN);
        fill_one(f, s, (int)i, n / 2, SPAN);
        move_one(f, d, s, n, SPAN);
        move_one(f, s + rnd(20), s, n, SPAN);
    }
}

int main(void)
{
    static const struct host_test tests[] = {
        { "short", test_short },
        { "overlaps", test_overlaps },
        { "long", test_long },
    };
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
