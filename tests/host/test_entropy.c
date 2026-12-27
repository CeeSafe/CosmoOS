/*
 * test_entropy.c - The entropy sources' health tests (kernel/core/entropy_health.cee): a source that works is credited
 * what it always was, after what it has to show first, and one that repeats itself is told once and never credited
 * again. The CPU's instructions and the pool are the test's.
 */

#include "harness.h"

#include <kernel/entropy_types.h>
#include <kernel/random.h>

#include <arch/rng.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

static uint64_t g_x = 0x9E3779B97F4A7C15ull;
static uint64_t next(void)
{
    g_x ^= g_x << 13;
    g_x ^= g_x >> 7;
    g_x ^= g_x << 17;
    return g_x * 0x2545F4914F6CDD1Dull;
}

/* ---- the CPU ---- */

enum how { WELL, NONE, DEAF, STUCK, ONE_BYTE, LATE };
static enum how g_seed_how, g_random_how;
static unsigned g_seeds, g_randoms, g_attempts, g_good_from;

static bool give(enum how how, unsigned *n, uint64_t *v)
{
    g_attempts++;
    if (how == DEAF)
        return false;
    if (g_attempts % 3 != 0)          /* a good one fails now and then too */
        return false;
    *v = next();
    unsigned at = (*n)++;
    if (how == STUCK || (how == LATE && at >= g_good_from))
        *v = 0x123456789abcdef0ull;
    if (how == ONE_BYTE)              /* a third of the bytes are 0x55 */
        for (unsigned i = 0; i < 8; i += 3)
            *v = (*v & ~(0xffull << 8 * i)) | 0x55ull << 8 * i;
    return true;
}
bool arch_rng_has_seed(void) { return g_seed_how != NONE; }
bool arch_rng_has_random(void) { return g_random_how != NONE; }
bool arch_rng_seed64(uint64_t *v) { return give(g_seed_how, &g_seeds, v); }
bool arch_rng_random64(uint64_t *v) { return give(g_random_how, &g_randoms, v); }
const char *arch_rng_seed_name(void) { return "rdseed"; }
const char *arch_rng_random_name(void) { return "rdrand"; }

/* ---- the pool ---- */

static size_t g_mixed;
static unsigned g_bits;
void random_absorb(const void *buf, size_t len, unsigned bits)
{
    (void)buf;
    g_mixed += len;
    g_bits += bits;
}

static char g_log[1024];
static void log_hook(int level, const char *line)
{
    (void)level;
    size_t n = strlen(g_log);
    snprintf(g_log + n, sizeof(g_log) - n, "%s\n", line);
}

static void again(void)
{
    g_seeds = g_randoms = g_attempts = 0;
    g_mixed = g_bits = 0;
    g_log[0] = '\0';
}

/* ---- the tests: the sources are the kernel's for one boot, so their order counts ---- */

/* The two numbers of the proportion test and the two of the repetition test, from what they are to mean. */
static void test_numbers(void)
{
    double tail = 0, most = pow(2, -40);
    int c = 513;
    while (c > 0) {
        double term = exp(lgamma(513) - lgamma(c) - lgamma(514 - c) + (c - 1) * log(1.0 / 16) + (513 - c) * log(15.0 / 16));
        if (tail + term > most)
            break;
        tail += term;
        c--;
    }
    EXPECT(c == 78);
    EXPECT(1 + 40 / 4 == 11 && 1 + (40 + 31) / 32 == 3);
}

static uint8_t g_bytes[4096];

static void random_bytes(size_t n)
{
    for (size_t i = 0; i < n; i++)
        g_bytes[i] = (uint8_t)(next() >> 56);
}

/* The firmware's seed: looked at once, on its own. */
static void test_firmware(void)
{
    random_bytes(64);
    EXPECT(entropy_firmware_ok(g_bytes, 64) && entropy_firmware_ok(g_bytes, 16) && g_log[0] == '\0');
    memset(g_bytes, 0, 64);
    EXPECT(!entropy_firmware_ok(g_bytes, 64));
    EXPECT(strstr(g_log, "the firmware's seed failed its health test") != NULL);
    random_bytes(64);
    memset(g_bytes + 30, 0xff, 10);
    EXPECT(entropy_firmware_ok(g_bytes, 64));         /* ten in a row may be chance */
    g_bytes[40] = 0xff;
    EXPECT(!entropy_firmware_ok(g_bytes, 64));
    again();
}

/* A device: nothing of its first 1024 bytes, then all it gives; 32 MiB of good bytes raise no alarm. */
static void test_device(void)
{
    random_bytes(4096);
    EXPECT(!entropy_device_ok(g_bytes, 1000));
    EXPECT(!entropy_device_ok(g_bytes + 1000, 16));
    EXPECT(entropy_device_ok(g_bytes + 1016, 8));
    for (unsigned i = 0; i < 8192; i++) {
        random_bytes(4096);
        if (!entropy_device_ok(g_bytes, 4096)) {
            EXPECT(!"a good device refused");
            break;
        }
    }
    EXPECT(g_log[0] == '\0');
    /* It breaks, by one byte carried from one delivery to the next. */
    random_bytes(64);
    memset(g_bytes + 56, 7, 8);
    EXPECT(entropy_device_ok(g_bytes, 64));
    memset(g_bytes, 7, 2);
    EXPECT(entropy_device_ok(g_bytes, 2));
    EXPECT(!entropy_device_ok(g_bytes, 1));
    EXPECT(strstr(g_log, "the entropy device failed its health test") != NULL);
    again();
    random_bytes(4096);
    EXPECT(!entropy_device_ok(g_bytes, 4096) && !entropy_device_ok(g_bytes, 4096));
    EXPECT(g_log[0] == '\0');                         /* told once */
}

/* Good instructions are credited as before: 16 reads of the reseeding one, after 128 that only show what it is. */
static void test_cpu(void)
{
    g_seed_how = g_random_how = WELL;
    EXPECT(entropy_cpu(512) == 512);
    EXPECT(g_seeds == 128 + 16 && g_randoms == 0 && g_bits == 512 && g_mixed == (128 + 16) * 8);
    again();
    EXPECT(entropy_cpu(256) == 256 && g_seeds == 8);
    again();
    g_seed_how = NONE;
    EXPECT(entropy_cpu(512) == 512);
    EXPECT(g_randoms == 128 + 128 && g_bits == 512);
    again();
    /* None, or none that answers: nothing, and it ends. */
    g_random_how = NONE;
    EXPECT(entropy_cpu(512) == 0 && g_mixed == 0);
    g_seed_how = g_random_how = DEAF;
    EXPECT(entropy_cpu(512) == 0 && g_mixed == 0 && g_attempts == 20);
    again();
    for (unsigned i = 0; i < 2000; i++) {
        g_seed_how = i % 2 != 0 ? WELL : NONE;
        g_random_how = WELL;
        if (entropy_cpu(512) != 512) {
            EXPECT(!"a good instruction refused");
            break;
        }
    }
    EXPECT(g_log[0] == '\0');
    again();
}

/* The reseeding instruction sticks while the system runs: the other takes its place, and it is told once. */
static void test_cpu_breaks(void)
{
    g_seed_how = LATE;
    g_random_how = WELL;
    g_good_from = 5;
    EXPECT(entropy_cpu(512) == 512);
    EXPECT(g_seeds == 5 + 3 && g_bits == 512);        /* the third of the same word is too many */
    EXPECT(strstr(g_log, "random: rdseed failed its health test") != NULL && strstr(g_log, "rdrand") == NULL);
    again();
    g_seed_how = WELL;
    EXPECT(entropy_cpu(256) == 256 && g_seeds == 1 && g_randoms == 64 && g_log[0] == '\0');
    again();
    /* And then the other one too, by a byte that comes too often. */
    g_random_how = ONE_BYTE;
    EXPECT(entropy_cpu(512) < 512 && strstr(g_log, "random: rdrand failed its health test") != NULL);
    again();
    EXPECT(entropy_cpu(512) == 0 && g_mixed == 16);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "numbers", test_numbers },
        { "firmware", test_firmware },
        { "device", test_device },
        { "cpu", test_cpu },
        { "cpu-breaks", test_cpu_breaks },
    };
    harness_klog_min = 99;
    harness_klog_hook = log_hook;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
