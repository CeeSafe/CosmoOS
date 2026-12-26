/*
 * lxswap.c - Swap: memory on a disk (docs/compat/linux/testing.md). It
 * takes the machine's test disk ("cosmo-test-" in its serial) and no other,
 * and gives it back.
 *   refuse  what is no swap area, what is not there, and who may not ask
 *   on      a disk in use, in /proc/swaps, /proc/meminfo and sysinfo, and
 *           what else would write to it refused
 *   out     memory that goes when the program says so, and comes back
 *   fork    both processes read what was on the disk, each its own copy
 *   code    a page of code that went and came back runs
 *   race    two threads use pages that a third sends away all the time
 *   limit   a program that may have little in memory has the rest on the disk
 *   locked  mlockall keeps all of it
 *   off     a disk given back with pages on it, and none is lost
 * `lxswap need MIB` writes and reads that much memory at once, first with
 * the disk to put it on when `swap` follows (tools/swap-probe.py).
 */

#include "lxabi.h"

#if defined(__x86_64__)
#define N(x86, generic) x86
#else
#define N(x86, generic) generic
#endif
#define NR_mlockall N(151, 230)
#define NR_munlockall N(152, 231)
#define NR_swapon N(167, 224)
#define NR_swapoff N(168, 225)

enum { RW = LX_PROT_READ | LX_PROT_WRITE, RX = LX_PROT_READ | LX_PROT_EXEC, PRIVATE_ANON = 0x22, CHLD = 17,
       PAGEOUT = 21, DONTNEED = 4, PAGE = 4096, PAGES = 600, SLOTS = 1024 };
enum { E_PERM = 1, E_NOENT = 2, E_BUSY = 16, E_INVAL = 22 };
#define CLONE_THREAD_FLAGS 0x3d0f00ul   /* VM FS FILES SIGHAND THREAD SYSVSEM SETTLS PARENT_SETTID CHILD_CLEARTID */

static int g_failed;

static void check(int ok, const char *what)
{
    if (ok)
        return;
    g_failed = 1;
    lx_puts("lxswap: FAIL ");
    lx_puts(what);
    lx_puts("\n");
}
#define STR2(x) #x
#define STR(x) STR2(x)
#define CHECK(c) check((c), #c " (line " STR(__LINE__) ")")

/* ---- the disk, by /dev/blkctl (uapi/cosmo/blkctl.h) ---- */

struct command { uint16_t version, op; uint32_t count; uint64_t sector; char name[16], fstype[16]; };
struct device { char name[16], disk[16]; uint64_t sectors; uint32_t sector_size, flags; uint8_t rest[48]; };
enum { LIST = 1, READ = 2, WRITE = 3, MOUNTED = 8, TEST = 16 };

static char g_disk[32] = "/dev/";
static uint32_t g_sector;
static uint64_t g_sectors;
static uint8_t g_was[PAGE], g_header[PAGE];

static long disk_page0(int op, uint8_t *page)
{
    static uint8_t m[sizeof(struct command) + PAGE];
    struct command *c = (struct command *)m;
    c->version = 1;
    c->op = (uint16_t)op;
    c->count = PAGE / g_sector;
    c->sector = 0;
    for (int i = 0; i < 16; i++)
        c->name[i] = g_disk[5 + i];
    long fd = sc4(LX_openat, -100, "/dev/blkctl", 2, 0), n = sizeof(*c);
    if (op == WRITE)
        for (int i = 0; i < PAGE; i++)
            m[n++] = page[i];
    long rc = sc3(LX_write, fd, m, n);
    if (rc == n && op == READ)
        rc = sc3(LX_read, fd, page, PAGE);
    sc1(LX_close, fd);
    return rc;
}

static int find_disk(void)
{
    static uint8_t list[8 + 40 * sizeof(struct device)];
    struct command c = { .version = 1, .op = LIST };
    long fd = sc4(LX_openat, -100, "/dev/blkctl", 2, 0);
    long rc = sc3(LX_write, fd, &c, sizeof(c)), n = rc < 0 ? rc : sc3(LX_read, fd, list, sizeof(list));
    sc1(LX_close, fd);
    for (long at = 8; at + (long)sizeof(struct device) <= n; at += sizeof(struct device)) {
        const struct device *d = (const struct device *)(list + at);
        if ((d->flags & (TEST | MOUNTED)) != TEST || d->disk[0] != 0 || d->sectors * d->sector_size < SLOTS * PAGE ||
            d->name[0] != 'v')
            continue;
        for (int i = 0; i < 16; i++)
            g_disk[5 + i] = d->name[i];
        g_sector = d->sector_size;
        g_sectors = d->sectors;
        return 1;
    }
    return 0;
}

/* ---- what /proc says ---- */

static char g_text[4096];
static const char *text(const char *path)
{
    long fd = sc4(LX_openat, -100, path, 0, 0), n = 0, got;
    while (n < (long)sizeof(g_text) - 1 && (got = sc3(LX_read, fd, g_text + n, sizeof(g_text) - 1 - n)) > 0)
        n += got;
    sc1(LX_close, fd);
    g_text[n] = 0;
    return g_text;
}

/* The `nth` number after `what` in a file, or -1. */
static long number(const char *path, const char *what, int nth)
{
    for (const char *p = text(path); *p; p++) {
        int i = 0;
        while (what[i] && p[i] == what[i])
            i++;
        if (what[i])
            continue;
        for (p += i; *p; p++) {
            if (*p < '0' || *p > '9')
                continue;
            long v = 0;
            for (; *p >= '0' && *p <= '9'; p++)
                v = v * 10 + *p - '0';
            if (--nth == 0)
                return v;
        }
        return -1;
    }
    return -1;
}
static long swapped(void) { return number("/proc/self/status", "VmSwap:", 1); }          /* kB, set aside too */
static long on_disk(void) { return number("/proc/swaps", "partition", 2); }              /* kB */

/* ---- memory ---- */

static uint32_t *g_mem;
static uint32_t value(long page, uint32_t salt) { return (uint32_t)page * 2654435761u + salt; }
static void fill(uint32_t salt)
{
    for (long p = 0; p < PAGES; p++)
        for (long k = 0; k < PAGE / 4; k += 111)
            g_mem[p * (PAGE / 4) + k] = value(p, salt) + (uint32_t)k;
}
static long wrong(uint32_t salt)
{
    long bad = 0;
    for (long p = 0; p < PAGES; p++)
        for (long k = 0; k < PAGE / 4; k += 111)
            bad += g_mem[p * (PAGE / 4) + k] != value(p, salt) + (uint32_t)k;
    return bad;
}
static long go(void) { return sc3(LX_madvise, g_mem, PAGES * PAGE, PAGEOUT); }

static void part(const char *name, void (*fn)(void))
{
    int before = g_failed;
    g_failed = 0;
    fn();
    if (!g_failed)
        lx_part_ok("lxswap", name);
    g_failed |= before;
}

static long wait_for(long pid)
{
    int status = -1;
    return sc4(LX_wait4, pid, &status, 0, 0) == pid ? status : -1;
}

static void refuse(void)
{
    CHECK(sc2(NR_swapon, "/dev/nothing", 0) == -E_NOENT && sc2(NR_swapon, "/etc/passwd", 0) == -E_INVAL);
    CHECK(sc2(NR_swapon, g_disk, 1l << 30) == -E_INVAL && sc1(NR_swapoff, g_disk) == -E_INVAL);
    g_header[1024] = 1;
    g_header[1028] = (SLOTS - 1) & 0xff;
    g_header[1029] = (SLOTS - 1) >> 8;
    CHECK(disk_page0(WRITE, g_header) > 0 && sc2(NR_swapon, g_disk, 0) == -E_INVAL);   /* no name at its end */
    for (int i = 0; i < 10; i++)
        g_header[PAGE - 10 + i] = (uint8_t)"SWAPSPACE2"[i];
    CHECK(disk_page0(WRITE, g_header) > 0);
    long pid = sc5(LX_clone, CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        sc3(LX_setresuid, 1000, 1000, 1000);
        lx_exit(sc2(NR_swapon, g_disk, 0) == -E_PERM && sc1(NR_swapoff, g_disk) == -E_PERM ? 0 : 1);
    }
    CHECK(wait_for(pid) == 0);
}

static void on(void)
{
    uint64_t info[14];
    CHECK(number("/proc/meminfo", "SwapTotal:", 1) == 0 && on_disk() == -1);
    CHECK(sc2(NR_swapon, g_disk, 0x8005) == 0);                        /* a priority, which changes nothing */
    CHECK(sc2(NR_swapon, g_disk, 0) == -E_BUSY);
    CHECK(number("/proc/meminfo", "SwapTotal:", 1) == (SLOTS - 1) * 4 && number("/proc/swaps", "partition", 1) == (SLOTS - 1) * 4);
    CHECK(number("/proc/meminfo", "SwapFree:", 1) == (SLOTS - 1) * 4 && on_disk() == 0);
    CHECK(sc1(LX_sysinfo, info) == 0 && info[8] == (SLOTS - 1) * PAGE && info[9] == info[8]);
    CHECK(disk_page0(WRITE, g_header) == -E_BUSY);
    CHECK(sc5(LX_mount, g_disk, "/tmp", "cosmofs", 0, 0) == -E_BUSY);
}

static void out(void)
{
    long at = sc6(LX_mmap, 0, PAGES * PAGE, RW, PRIVATE_ANON, -1, 0);
    CHECK(at > 0);
    g_mem = (uint32_t *)at;
    fill(1);
    CHECK(go() == 0 && swapped() >= PAGES * 4 && on_disk() >= PAGES * 4);
    CHECK(wrong(1) == 0 && on_disk() == 0);
    for (uint32_t round = 2; round < 5; round++) {
        fill(round);
        CHECK(go() == 0 && wrong(round) == 0);
    }
    /* Half of them are to be zeros again, wherever they are. */
    CHECK(go() == 0 && sc3(LX_madvise, g_mem, PAGES / 2 * PAGE, DONTNEED) == 0);
    long bad = 0;
    for (long i = 0; i < PAGES / 2 * (PAGE / 4); i++)
        bad += g_mem[i] != 0;
    for (long p = PAGES / 2; p < PAGES; p++)
        bad += g_mem[p * (PAGE / 4)] != value(p, 4);
    CHECK(bad == 0 && on_disk() == 0);
}

static void fork_(void)
{
    fill(7);
    CHECK(go() == 0 && on_disk() >= PAGES * 4);
    long pid = sc5(LX_clone, CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        int ok = wrong(7) == 0;
        fill(8);
        lx_exit(ok && go() == 0 && wrong(8) == 0 ? 0 : 1);
    }
    CHECK(wrong(7) == 0 && go() == 0 && wrong(7) == 0 && wait_for(pid) == 0 && wrong(7) == 0 && on_disk() == 0);
}

static void code(void)
{
    volatile uint8_t *p = (volatile uint8_t *)sc6(LX_mmap, 0, PAGE, RW, PRIVATE_ANON, -1, 0);
    long right = 0;
    for (int i = 0; i < 20; i++) {
        CHECK(sc3(LX_mprotect, p, PAGE, RW) == 0);
#if defined(__x86_64__)
        p[0] = 0xb8, p[1] = (uint8_t)i, p[2] = p[3] = p[4] = 0, p[5] = 0xc3;           /* mov eax, i; ret */
#else
        *(volatile uint32_t *)p = 0x52800000u | (uint32_t)i << 5;                      /* mov w0, #i */
        *(volatile uint32_t *)(p + 4) = 0xd65f03c0u;                                    /* ret */
#endif
        CHECK(sc3(LX_madvise, p, PAGE, PAGEOUT) == 0 && sc3(LX_mprotect, p, PAGE, RX) == 0);
        right += ((int (*)(void))(uintptr_t)p)() == i;   /* the kernel made it visible to a fetch */
        CHECK(sc3(LX_madvise, p, PAGE, PAGEOUT) == 0);
        right += ((int (*)(void))(uintptr_t)p)() == i;
    }
    CHECK(right == 40);
    sc2(LX_munmap, p, PAGE);
}

static char g_stack[2][16384] __attribute__((aligned(16)));
static uint64_t g_tcb[2][16];
static uint32_t g_stop, g_laps[2];
static int counter(void *arg)
{
    long me = (long)arg;
    while (!__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) {
        for (long p = me; p < 64; p += 2)
            g_mem[p * (PAGE / 4) + 5]++;
        __atomic_store_n(&g_laps[me], g_laps[me] + 1, __ATOMIC_RELEASE);
    }
    return 0;
}
static uint32_t laps(int k) { return __atomic_load_n(&g_laps[k], __ATOMIC_ACQUIRE); }

/* Two threads count in 32 pages each while a third sends all of them out, eight times, and each time both have counted on. */
static void race(void)
{
    int32_t ptid[2], ctid[2] = { 1, 1 };
    volatile int32_t *gone = ctid;
    for (long p = 0; p < 64; p++)
        g_mem[p * (PAGE / 4) + 5] = 0;
    g_stop = g_laps[0] = g_laps[1] = 0;
    for (long k = 0; k < 2; k++) {
        g_tcb[k][0] = (uint64_t)(uintptr_t)g_tcb[k];
        CHECK(lx_clone(counter, g_stack[k] + sizeof(g_stack[k]), (void *)k, CLONE_THREAD_FLAGS, &ptid[k], &ctid[k],
                       g_tcb[k]) > 0);
    }
    for (int round = 0; round < 8; round++) {
        uint32_t was[2] = { laps(0), laps(1) };
        CHECK(sc3(LX_madvise, g_mem, 64 * PAGE, PAGEOUT) == 0);
        while (laps(0) - was[0] < 2 || laps(1) - was[1] < 2)
            sc0(LX_sched_yield);
    }
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    while (gone[0] != 0 || gone[1] != 0)
        sc0(LX_sched_yield);
    long bad = 0;
    for (long p = 0; p < 64; p++)
        bad += g_mem[p * (PAGE / 4) + 5] != g_laps[p & 1];
    CHECK(bad == 0);
}

/* The disk's 4 MiB and 1 MiB in memory hold 900 pages, whatever the machine has; without the disk they would not. */
static void limit(void)
{
    enum { MANY = 900, RSS = 5 };
    CHECK(wrong(8) >= 0);   /* all of the parent's are in memory */
    long pid = sc5(LX_clone, CHLD, 0, 0, 0, 0);
    if (pid == 0) {
        uint64_t few[2] = { 1 << 20, 1 << 20 };
        sc2(LX_munmap, g_mem, PAGES * PAGE);
        uint32_t *m = (uint32_t *)sc6(LX_mmap, 0, MANY * PAGE, RW, PRIVATE_ANON, -1, 0);
        long bad = sc4(LX_prlimit64, 0, RSS, few, 0) != 0;
        for (uint32_t round = 0; round < 3; round++)
            for (long p = 0; p < MANY; p++) {
                bad += round != 0 && m[p * (PAGE / 4) + 9] != value(p, round - 1);
                m[p * (PAGE / 4) + 9] = value(p, round);
            }
        lx_exit(bad == 0 && on_disk() >= (MANY - 256) * 4 / 2 ? 0 : 1);
    }
    CHECK(wait_for(pid) == 0 && on_disk() == 0);
}

static void locked(void)
{
    fill(9);
    CHECK(wrong(9) == 0);
    long before = swapped();
    CHECK(sc1(NR_mlockall, 3) == 0 && go() == 0 && swapped() <= before);
    CHECK(sc0(NR_munlockall) == 0 && go() == 0 && swapped() >= PAGES * 4 && wrong(9) == 0);
}

static void off(void)
{
    fill(10);
    CHECK(go() == 0 && on_disk() >= PAGES * 4);
    CHECK(sc1(NR_swapoff, g_disk) == 0 && sc1(NR_swapoff, g_disk) == -E_INVAL);
    CHECK(wrong(10) == 0 && swapped() == 0 && on_disk() == -1 && go() == 0 && swapped() == 0);
    sc2(LX_munmap, g_mem, PAGES * PAGE);
    CHECK(disk_page0(WRITE, g_was) > 0);
}

/* Every page differs from every other and from what it held a round ago. */
static int need(long mib, int with_swap)
{
    if (with_swap) {
        CHECK(find_disk());
        uint32_t last = (uint32_t)(g_sectors * g_sector / PAGE) - 1;
        g_header[1024] = 1;
        for (int i = 0; i < 4; i++)
            g_header[1028 + i] = (uint8_t)(last >> (8 * i));
        for (int i = 0; i < 10; i++)
            g_header[PAGE - 10 + i] = (uint8_t)"SWAPSPACE2"[i];
        CHECK(disk_page0(WRITE, g_header) > 0 && sc2(NR_swapon, g_disk, 0) == 0);
    }
    long pages = mib << 8, at = sc6(LX_mmap, 0, pages * PAGE, RW, PRIVATE_ANON, -1, 0), bad = 0;
    CHECK(at > 0);
    if (g_failed)
        return 1;
    g_mem = (uint32_t *)at;
    for (uint32_t round = 0; round < 3; round++)
        for (long p = 0; p < pages; p++) {
            uint32_t *w = g_mem + p * (PAGE / 4);
            if (round)
                bad += w[0] != value(p, round - 1) || w[PAGE / 4 - 1] != ~value(p, round - 1);
            w[0] = value(p, round);
            w[PAGE / 4 - 1] = ~value(p, round);
        }
    CHECK(bad == 0);
    lx_puts(g_failed ? "lxswap: need FAIL\n" : "lxswap: need ok\n");
    return g_failed;
}

int main(int argc, char **argv)
{
    if (argc > 2) {
        long mib = 0;
        for (const char *p = argv[2]; *p >= '0' && *p <= '9'; p++)
            mib = mib * 10 + *p - '0';
        return need(mib, argc > 3);
    }
    if (!find_disk() || disk_page0(READ, g_was) != PAGE) {
        lx_puts("lxswap: FAIL no test disk\n");
        return 1;
    }
    part("refuse", refuse);
    part("on", on);
    part("out", out);
    part("fork", fork_);
    part("code", code);
    part("race", race);
    part("limit", limit);
    part("locked", locked);
    part("off", off);
    lx_puts(g_failed ? "lxswap: FAIL\n" : "lxswap: ok\n");
    return g_failed;
}
