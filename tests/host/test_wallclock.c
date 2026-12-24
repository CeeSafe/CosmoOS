/*
 * test_wallclock.c - Host test of the steered wall clock
 * (kernel/timer/wallclock.cee; docs/kernel/timer/design.md, "Steering the
 * wall clock"): setting and stepping; a frequency correction and a tick
 * correction over a day; adjtime's rate; an offset worked off by the loop,
 * with a timer that comes late; a machine whose counter is 80 parts per
 * million fast, kept in step from an NTP client's offsets; the refusals and
 * status of adjtimex(2); and, throughout, a clock that steering never moves
 * backward. The monotonic clock and the one timer are the test's.
 */

#include "harness.h"

#include <kernel/errno.h>
#include <kernel/timer.h>
#include <kernel/wallclock_types.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SEC 1000000000ull
#define ADJ_OFFSET 0x0001u
#define ADJ_FREQUENCY 0x0002u
#define ADJ_MAXERROR 0x0004u
#define ADJ_ESTERROR 0x0008u
#define ADJ_STATUS 0x0010u
#define ADJ_TIMECONST 0x0020u
#define ADJ_SETOFFSET 0x0100u
#define ADJ_MICRO 0x1000u
#define ADJ_NANO 0x2000u
#define ADJ_TICK 0x4000u
#define ADJ_SINGLESHOT 0x8001u
#define ADJ_SS_READ 0xa001u
#define STA_PLL 0x0001u
#define STA_UNSYNC 0x0040u
#define STA_NANO 0x2000u

static uint64_t g_now;
static struct timer *g_armed;
static uint64_t g_late;     /* how late each timer fires */
static unsigned g_fired;

uint64_t clock_now_ns(void) { return g_now; }
void *kzalloc(size_t size) { return calloc(1, size); }
void kfree(void *p) { free(p); }

void timer_setup(struct timer *t, timer_fn fn, void *arg)
{
    memset(t, 0, sizeof(*t));
    t->fn = fn;
    t->arg = arg;
}

void timer_start(struct timer *t, uint64_t delay_ns)
{
    EXPECT(g_armed == NULL);     /* a pending timer started again is a kernel bug */
    t->expires_ns = g_now + delay_ns;
    g_armed = t;
}

/* The monotonic clock on to `to`, firing the timer on the way; the wall clock never goes back. */
static void run_to(uint64_t to)
{
    uint64_t wall = clock_realtime_ns();
    while (g_armed != NULL && g_armed->expires_ns + g_late <= to) {
        struct timer *t = g_armed;
        g_now = t->expires_ns + g_late;
        uint64_t before = clock_realtime_ns();
        EXPECT(before >= wall);
        g_armed = NULL;
        g_fired++;
        t->fn(t, t->arg);
        wall = clock_realtime_ns();
        EXPECT(wall >= before - 1 && wall <= before + 1);   /* the point moves along the line */
    }
    g_now = to;
    EXPECT(clock_realtime_ns() + 1 >= wall);
}

static int adjust(struct wallclock_adjust *a)
{
    return clock_adjust(a);
}

static int64_t wall_minus(uint64_t base)
{
    return (int64_t)(clock_realtime_ns() - base);
}

/* A clock as at boot: set, nothing left to work off, no correction. */
static void fresh(uint64_t wall)
{
    struct wallclock_adjust a = { .modes = ADJ_STATUS | ADJ_FREQUENCY | ADJ_TICK | ADJ_TIMECONST | ADJ_MICRO,
                                  .tick = 10000, .status = 0, .constant = 0 };
    g_late = 0;
    clock_set_realtime_ns(wall);
    EXPECT(adjust(&a) >= 0);
    run_to(g_now + 2 * SEC);
    EXPECT(g_armed == NULL);
    clock_set_realtime_ns(wall);
    g_fired = 0;
}

static void test_set(void)
{
    g_now = 5 * SEC;
    clock_set_realtime_ns(1000 * SEC);
    EXPECT(clock_realtime_ns() == 1000 * SEC);
    g_now += 123456789;
    EXPECT(clock_realtime_ns() == 1000 * SEC + 123456789);
    /* Before the monotonic zero, and back. */
    clock_set_realtime_ns(3);
    EXPECT(clock_realtime_ns() == 3);
    g_now += 10;
    EXPECT(clock_realtime_ns() == 13);
    /* A reading a little before the point, as another CPU's counter gives. */
    g_now -= 12;
    EXPECT(clock_realtime_ns() == 1);
    g_now += 12;
    /* Steps, forward and back; the clock is no longer synchronized. */
    fresh(1000 * SEC);
    struct wallclock_adjust a = { .modes = ADJ_SETOFFSET, .seconds = 2, .fraction = 500000 };
    EXPECT(adjust(&a) == 5 && (a.status & STA_UNSYNC));
    EXPECT(clock_realtime_ns() == 1002 * SEC + 500000000);
    EXPECT(a.seconds == 1002 && a.fraction == 500000);
    a = (struct wallclock_adjust){ .modes = ADJ_SETOFFSET | ADJ_NANO, .seconds = -3, .fraction = 499999999 };
    EXPECT(adjust(&a) == 5);
    EXPECT(clock_realtime_ns() == 999 * SEC + 999999999);
    EXPECT(a.fraction == 999999999 && (a.status & STA_NANO));
}

static void test_rate(void)
{
    /* 100 ppm slow for a day, then back to its own rate, continuous all the way. */
    fresh(1000 * SEC);
    uint64_t t0 = g_now;
    struct wallclock_adjust a = { .modes = ADJ_FREQUENCY, .freq = -100 * 65536 };
    EXPECT(adjust(&a) >= 0 && a.freq == -100 * 65536);
    EXPECT(g_armed == NULL);                             /* a constant rate needs no timer */
    run_to(t0 + 86400 * SEC);
    int64_t off = wall_minus(1000 * SEC) - (int64_t)(86400 * SEC);
    EXPECT(off > -8640000000ll - 100000 && off < -8640000000ll + 100000);
    a = (struct wallclock_adjust){ .modes = ADJ_FREQUENCY, .freq = 0 };
    EXPECT(adjust(&a) >= 0);
    uint64_t w = clock_realtime_ns();
    g_now += 1000 * SEC;
    EXPECT(clock_realtime_ns() == w + 1000 * SEC);
    /* Past 500 ppm it is held there. */
    a = (struct wallclock_adjust){ .modes = ADJ_FREQUENCY, .freq = 1000000ll * 65536 };
    EXPECT(adjust(&a) >= 0 && a.freq == 500 * 65536);
    /* The tick: 10 us of 10,000 is a thousandth. */
    fresh(1000 * SEC);
    a = (struct wallclock_adjust){ .modes = ADJ_TICK, .tick = 10010 };
    EXPECT(adjust(&a) >= 0 && a.tick == 10010);
    g_now += 1000 * SEC;
    off = wall_minus(1000 * SEC) - (int64_t)(1000 * SEC);
    EXPECT(off > 999990000 && off < 1000010000);
    /* Years at a rate: the product stays within 64 bits. */
    g_now += 20ull * 365 * 86400 * SEC;
    off = wall_minus(1000 * SEC) - (int64_t)(1000 * SEC + 20ull * 365 * 86400 * SEC);
    EXPECT(off > 630000ll * (int64_t)SEC && off < 632000ll * (int64_t)SEC);
}

static void test_adjtime(void)
{
    static const uint64_t lates[] = { 0, 10000000, 700000000 };
    for (unsigned k = 0; k < 3; k++) {
        fresh(1000 * SEC);
        g_late = lates[k];
        uint64_t t0 = g_now;
        struct wallclock_adjust a = { .modes = ADJ_SINGLESHOT, .offset = -100000 };   /* 100 ms back */
        EXPECT(adjust(&a) >= 0 && a.offset == 0);
        run_to(t0 + 100 * SEC);
        int64_t off = wall_minus(1000 * SEC) - (int64_t)(100 * SEC);
        EXPECT(off <= -49000000 && off >= -51000000);                                  /* 500 us a second */
        a = (struct wallclock_adjust){ .modes = ADJ_SS_READ, .offset = 77 };
        EXPECT(adjust(&a) >= 0 && a.offset <= -49000 && a.offset >= -51000);
        run_to(t0 + 260 * SEC);
        off = wall_minus(1000 * SEC) - (int64_t)(260 * SEC);
        if (off <= -100001000 || off >= -99999000)
            printf("adjtime: late %llu: %lld\n", (unsigned long long)g_late, (long long)off);
        EXPECT(off > -100002000 && off < -99998000);
        EXPECT(g_armed == NULL);
    }
    /* A new one takes the old one's place, and says what was left. */
    fresh(1000 * SEC);
    struct wallclock_adjust a = { .modes = ADJ_SINGLESHOT, .offset = 1000000 };
    EXPECT(adjust(&a) >= 0);
    run_to(g_now + 10 * SEC);
    a = (struct wallclock_adjust){ .modes = ADJ_SINGLESHOT, .offset = 0 };
    EXPECT(adjust(&a) >= 0 && a.offset == 995000);
    run_to(g_now + 10 * SEC);
    EXPECT(g_armed == NULL);
}

static void test_offset(void)
{
    /* Without STA_PLL an offset is not taken. */
    fresh(1000 * SEC);
    struct wallclock_adjust a = { .modes = ADJ_OFFSET, .offset = 10000 };
    EXPECT(adjust(&a) >= 0 && a.offset == 0 && g_armed == NULL);
    /* With it: worked off, less each second, and the frequency hardly moved by one sample. */
    a = (struct wallclock_adjust){ .modes = ADJ_OFFSET | ADJ_STATUS | ADJ_TIMECONST | ADJ_NANO | ADJ_MAXERROR | ADJ_ESTERROR,
                                   .status = STA_PLL, .constant = 0, .offset = 10000000, .maxerror = 5, .esterror = 5 };
    EXPECT(adjust(&a) == 0);
    EXPECT(a.offset == 10000000 && a.freq == 0 && a.maxerror == 5);
    uint64_t t0 = g_now;
    run_to(t0 + SEC);
    EXPECT(wall_minus(1000 * SEC) >= (int64_t)SEC + 2499990 && wall_minus(1000 * SEC) <= (int64_t)SEC + 2500010);
    run_to(t0 + 120 * SEC);
    int64_t off = wall_minus(1000 * SEC) - (int64_t)(120 * SEC);
    EXPECT(off > 9999000 && off < 10001000);
    EXPECT(g_armed == NULL);
    /* The error grows by 500 us a second, and at 16 s the clock says it is not synchronized. */
    a = (struct wallclock_adjust){ .modes = 0 };
    EXPECT(adjust(&a) == 0 && a.maxerror == 5 + 120 * 500);
    g_now += 40000 * SEC;
    a = (struct wallclock_adjust){ .modes = 0 };
    EXPECT(adjust(&a) == 5 && a.maxerror == 16000000 && (a.status & STA_UNSYNC));
}

/* A client like BusyBox's ntpd: every `poll` seconds the offset it measures, with noise, into the loop. The machine's
 * counter runs `ppm` fast of the true time. */
static void track(int ppm, unsigned poll, int constant, uint64_t late, unsigned hours, int64_t within)
{
    fresh(1000 * SEC);
    g_late = late;
    uint64_t mono0 = g_now, true_ns = 0;
    unsigned rng = 12345;
    int64_t worst = 0;
    struct wallclock_adjust a = { 0 };
    for (unsigned s = 0; s < hours * 3600; s += poll) {
        true_ns += poll * SEC;
        run_to(mono0 + true_ns + (uint64_t)((int64_t)(true_ns / 1000000) * ppm));
        int64_t error = wall_minus(1000 * SEC) - (int64_t)true_ns;    /* ahead of the truth */
        rng = rng * 1103515245u + 12345u;
        int64_t noise = (int64_t)(rng >> 16 & 0x3ff) * 200 - 102400;  /* a tenth of a millisecond */
        a = (struct wallclock_adjust){ .modes = ADJ_OFFSET | ADJ_STATUS | ADJ_TIMECONST | ADJ_MAXERROR | ADJ_ESTERROR,
                                       .status = STA_PLL, .constant = constant, .offset = (-error + noise) / 1000,
                                       .maxerror = 1000, .esterror = 100 };
        EXPECT(adjust(&a) == 0);
        if (s > hours * 3600 * 3 / 4 && llabs(error) > worst)
            worst = llabs(error);
    }
    double freq = (double)a.freq / 65536;
    printf("track: %d ppm fast, every %u s, constant %d: within %lld us in the last quarter, frequency %.2f ppm\n", ppm, poll,
           constant, (long long)worst / 1000, freq);
    EXPECT(worst < within);
    EXPECT(freq < -ppm + 5 && freq > -ppm - 5);
}

static void test_track(void)
{
    track(80, 32, 1, 0, 12, 1000000);
    track(80, 64, 2, 10000000, 24, 1000000);
    track(-200, 16, 0, 3000000, 12, 1000000);
}

static void test_refusals(void)
{
    fresh(1000 * SEC);
    static const struct wallclock_adjust bad[] = {
        { .modes = 0x8000u },
        { .modes = ADJ_TICK, .tick = 8999 },
        { .modes = ADJ_TICK, .tick = 11001 },
        { .modes = ADJ_SETOFFSET, .fraction = -1 },
        { .modes = ADJ_SETOFFSET, .fraction = 1000000 },
        { .modes = ADJ_SETOFFSET | ADJ_NANO, .fraction = 1000000000 },
        { .modes = ADJ_SETOFFSET, .seconds = INT64_MAX },
        { .modes = ADJ_SETOFFSET, .seconds = INT64_MIN },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        struct wallclock_adjust a = bad[i];
        EXPECT(adjust(&a) == -EINVAL);
        EXPECT(clock_realtime_ns() == 1000 * SEC);
    }
    /* What needs the privilege. */
    struct wallclock_adjust a = { .modes = 0 };
    EXPECT(!clock_adjust_changes(&a));
    a.modes = ADJ_SS_READ;
    EXPECT(!clock_adjust_changes(&a));
    a.modes = ADJ_SINGLESHOT;
    EXPECT(clock_adjust_changes(&a));
    a.modes = ADJ_STATUS;
    EXPECT(clock_adjust_changes(&a));
    /* The extremes a caller can write into every field. */
    static const int64_t ends[] = { INT64_MIN, INT64_MIN + 1, -1, 0, 1, INT64_MAX - 1, INT64_MAX };
    for (unsigned i = 0; i < 7; i++) {
        for (unsigned j = 0; j < 7; j++) {
            a = (struct wallclock_adjust){ .modes = ADJ_OFFSET | ADJ_FREQUENCY | ADJ_MAXERROR | ADJ_ESTERROR | ADJ_STATUS | ADJ_TIMECONST,
                                           .status = STA_PLL | (j & 1 ? STA_NANO : 0) | 0x8, .offset = ends[i], .freq = ends[j],
                                           .maxerror = ends[i], .esterror = ends[j], .constant = ends[i] };
            EXPECT(adjust(&a) >= 0);
            a = (struct wallclock_adjust){ .modes = ADJ_SINGLESHOT, .offset = ends[j] };
            EXPECT(adjust(&a) >= 0);
            run_to(g_now + (i + 1) * 700 * SEC);
        }
    }
    a = (struct wallclock_adjust){ .modes = ADJ_SINGLESHOT, .offset = 0 };
    EXPECT(adjust(&a) >= 0);
    fresh(1000 * SEC);
}

static const struct host_test tests[] = {
    { "wallclock set and step", test_set },
    { "wallclock rate", test_rate },
    { "wallclock adjtime", test_adjtime },
    { "wallclock offset", test_offset },
    { "wallclock kept in step", test_track },
    { "wallclock refusals", test_refusals },
};

int main(void)
{
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
