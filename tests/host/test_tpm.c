/*
 * test_tpm.c - The TPM 2.0's driver whole (drivers/acpi/tpm.cee) against a simulated chip: the test's registers, ACPI
 * tables, clock and /dev. The chip answers a command with its bytes turned round, and says so when the driver breaks
 * a rule of either way in: a byte with no command open or past the count, a start without the whole command, a
 * register touched without the locality.
 *
 *   absent    no table, a table too short, a way the driver does not know, no chip behind the registers: no device
 *   found     the FIFO where the DSDT says, the command buffers; a chip that the firmware did not start
 *   fifo      commands and answers of every length, with counts from 1 to 64 and registers slow to follow
 *   buffers   the same through memory
 *   faults    a chip that stops at each step, an answer with a length that cannot be: an error, and the next command
 *             works
 *   device    one open at a time, whole commands, an answer in pieces
 *   registers what /sys shows of them
 *   aml       a DSDT cut at every length, and 20,000 with bytes changed: nothing read outside them
 */

#include "harness.h"

#include <kernel/acpi.h>
#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/mutex.h>
#include <kernel/vfs.h>
#include <kernel/vmm.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void tpm_init(void);
bool tpm_there(void);
bool tpm_register(uint32_t i, uint8_t *out);

/* ---- the machine ---- */

#define FIFO_PA 0x0c000000ull
#define CRB_PA 0xfed40000ull
#define PAGE 4096u

static uint64_t g_now;
static int g_lock[2];
static unsigned g_taken;        /* how often one was */
static const struct mutex *g_mutex[2];
static int g_mutexes;
static const struct chrdev_ops *g_ops;
static uint8_t g_table[80], g_fadt[160];
static uint8_t *g_dsdt;
static size_t g_dsdt_len;
static int g_has_table;
static char g_line[256];
static long g_live;

uint64_t clock_now_ns(void) { return g_now; }
void thread_sleep_ns(uint64_t ns) { g_now += ns; }
void *kmalloc(size_t size, unsigned flags)
{
    (void)flags;
    g_live++;
    return calloc(1, size);
}
void kfree(void *p)
{
    g_live -= p != NULL;
    free(p);
}
static int which(const struct mutex *m)
{
    for (int i = 0; i < g_mutexes; i++)
        if (g_mutex[i] == m)
            return i;
    EXPECT(g_mutexes < 2);
    g_mutex[g_mutexes] = m;
    return g_mutexes++;
}
void mutex_init(struct mutex *m, const char *name)
{
    (void)name;
    g_lock[which(m)] = 0;
}
void mutex_lock(struct mutex *m)
{
    EXPECT(g_lock[which(m)]++ == 0);
    g_taken++;
}
void mutex_unlock(struct mutex *m)
{
    EXPECT(--g_lock[which(m)] == 0);
}
const struct acpi_sdt_header *acpi_find_table(const char *signature)
{
    if (memcmp(signature, "TPM2", 4) == 0)
        return g_has_table ? (const void *)g_table : NULL;
    return memcmp(signature, "FACP", 4) == 0 ? (const void *)g_fadt : NULL;
}
const void *acpi_map(paddr_t pa, size_t len)
{
    return pa == 0x7000 && len <= g_dsdt_len ? g_dsdt : NULL;
}
vaddr_t vm_map_phys(paddr_t pa, size_t size, uint32_t prot, enum vm_cache cache)
{
    EXPECT((pa & (PAGE - 1)) == 0 && (size & (PAGE - 1)) == 0 && prot == VM_PROT_RW && cache == VM_CACHE_UC);
    return (vaddr_t)pa + 0x100000000ull;
}
int ramfs_mkchr(const char *path, uint32_t mode, const struct chrdev_ops *ops, void *priv, struct vnode **out)
{
    EXPECT(strcmp(path, "/dev/tpm0") == 0 && mode == 0600 && priv == NULL && out == NULL);
    g_ops = ops;
    return 0;
}

/* ---- the chip ---- */

enum fault { NONE, NO_LOCALITY, NO_READY, NO_COUNT, SHORT, GREEDY, NO_ANSWER, LONG_ANSWER, TINY_ANSWER, CUT_ANSWER, BROKEN };
static struct {
    bool crb, dead, unstarted;
    enum fault fault;
    bool ours, open, busy, answered;
    unsigned lag, wait;      /* how many looks a change takes to show; how many are left */
    unsigned burst, left;
    uint8_t in[8192], out[8192];
    size_t got, len, taken;
    unsigned commands;
    uint32_t cancel, start, request;
} g;
static uint8_t g_cmd[4096], g_ans[4096];
static uint64_t g_rng = 88172645463325252ull;

static unsigned rnd(unsigned n)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (unsigned)((g_rng >> 20) % n);
}
static uint32_t be32(const uint8_t *b)
{
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}
static void to32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v >> 24);
    b[1] = (uint8_t)(v >> 16);
    b[2] = (uint8_t)(v >> 8);
    b[3] = (uint8_t)v;
}

/* The answer to `n` bytes: a header, then the command's bytes past its own from the last to the first. */
static size_t answer(const uint8_t *in, size_t n, uint8_t *out)
{
    size_t len = n;
    g.commands++;
    uint32_t code = be32(in + 6), said = 0;
    if (code == 0x144) {
        g.unstarted = false;
        len = 10;
    } else if (g.unstarted) {
        said = 0x100;
        len = 10;
    } else if (code == 0x17a) {
        static const uint8_t who[] = { 0, 0, 0, 0, 6, 0, 0, 0, 1, 0, 0, 1, 5, 'T', 'E', ' ', 'S' };
        memcpy(out + 10, who, sizeof(who));
        len = 10 + sizeof(who);
    } else if (code == 0x17e) {
        /* TPM2_PCR_Read: a counter, the selection, one digest, which here is the register's number. */
        unsigned reg = 0;
        for (unsigned i = 0; i < 24; i++)
            if (in[17 + i / 8] & 1u << i % 8)
                reg = i;
        memset(out + 10, 0, 4);
        memcpy(out + 14, in + 10, 10);
        memcpy(out + 24, (const uint8_t[]){ 0, 0, 0, 1, 0, 32 }, 6);
        memset(out + 30, (int)reg, 32);
        len = 62;
    } else {
        for (size_t i = 10; i < n; i++)
            out[i] = in[n - 1 - (i - 10)];
    }
    out[0] = 0x80;
    out[1] = 1;
    to32(out + 2, (uint32_t)len);
    to32(out + 6, said);
    if (g.fault == LONG_ANSWER)
        to32(out + 2, 5000);
    if (g.fault == TINY_ANSWER)
        to32(out + 2, 9);
    if (g.fault == CUT_ANSWER)
        return len - 1;
    return len;
}
static size_t whole(void)
{
    return g.got < 6 ? SIZE_MAX : be32(g.in + 2);
}
static bool shown(void)
{
    if (g.wait == 0)
        return true;
    g.wait--;
    return false;
}

static uint32_t fifo_status(void)
{
    EXPECT(g.ours);
    if (!shown() || g.fault == NO_COUNT)
        return g.fault == NO_COUNT && g.open ? 0xc0 : 0;
    if (g.busy) {
        if (g.fault == NO_ANSWER)
            return 0x80;
        g.busy = false;
        g.answered = true;
        g.len = answer(g.in, g.got, g.out);
        g.taken = 0;
        g.left = 0;
    }
    if (g.answered) {
        if (g.taken == g.len)
            return 0x80 | 64 << 8;
        if (g.left == 0)
            g.left = 1 + rnd(g.burst);
        size_t have = g.len - g.taken;
        return 0x90 | (uint32_t)(g.left < have ? g.left : have) << 8;
    }
    if (g.fault == NO_READY || !g.open)
        return 0x80;
    if (g.left == 0 && g.got < whole())
        g.left = 1 + rnd(g.burst);
    return 0x80 | 0x40 | (g.fault == GREEDY || (g.got < whole() && !(g.fault == SHORT && g.got > 10)) ? 8 : 0) | g.left << 8;
}

uint8_t sim_rd8(uint64_t at)
{
    uint64_t pa = at - 0x100000000ull;
    if (g.crb) {
        EXPECT(pa >= CRB_PA + 0x880 && pa < CRB_PA + 0x880 + sizeof(g_ans) && g.start == 0 && g.commands > 0);
        return g_ans[pa - (CRB_PA + 0x880)];
    }
    if (pa == FIFO_PA)
        return (uint8_t)(0x81 | (g.ours && shown() ? 0x20 : 0));
    EXPECT(pa == FIFO_PA + 0x24 && g.ours && g.answered && g.left > 0 && g.taken < g.len);
    if (g.taken >= g.len || g.left == 0)
        return 0xff;
    if (--g.left == 0)
        g.wait = rnd(g.lag);
    return g.out[g.taken++];
}
void sim_wr8(uint64_t at, uint8_t v)
{
    uint64_t pa = at - 0x100000000ull;
    if (g.crb) {
        EXPECT(pa >= CRB_PA + 0x80 && pa < CRB_PA + 0x80 + 2048 && g.ours && (g.request & 1) == 0 && g.start == 0);
        g_cmd[(pa - (CRB_PA + 0x80)) & 4095] = v;
        return;
    }
    if (pa == FIFO_PA) {
        if (v == 2 && g.fault != NO_LOCALITY)
            g.ours = true;
        else if (v == 0x20)
            g.ours = false;
        else
            EXPECT(v == 2);
        g.wait = rnd(g.lag);
        return;
    }
    if (pa == FIFO_PA + 0x18) {
        if (v == 0x40) {
            g.open = true;
            g.busy = g.answered = false;
            g.got = 0;
            g.left = 0;
        } else {
            EXPECT(v == 0x20 && g.ours && g.open && g.got == whole());
            g.open = false;
            g.busy = true;
        }
        g.wait = rnd(g.lag);
        return;
    }
    EXPECT(pa == FIFO_PA + 0x24 && g.ours && g.open && g.left > 0 && g.got < whole() && g.got < sizeof(g.in));
    if (g.got < sizeof(g.in))
        g.in[g.got++] = v;
    if (g.left != 0 && --g.left == 0)
        g.wait = rnd(g.lag);
}
uint32_t sim_rd32(uint64_t at)
{
    uint64_t pa = at - 0x100000000ull;
    if (g.dead)
        return 0xffffffff;
    if (!g.crb) {
        if (pa == FIFO_PA + 0xf00)
            return 0x00011014;
        EXPECT(pa == FIFO_PA + 0x18);
        return fifo_status();
    }
    switch (pa - CRB_PA) {
    case 0x0c: return g.ours && shown();
    case 0x40:
        if (shown() && g.fault != NO_READY)
            g.request = 0;
        return g.request;
    case 0x44: return g.fault == BROKEN;
    case 0x4c:
        if (g.start && shown() && g.fault != NO_ANSWER) {
            g.start = 0;
            (void)answer(g_cmd, be32(g_cmd + 2), g_ans);
        }
        return g.start;
    case 0x58: return 2048;
    case 0x5c: return (uint32_t)CRB_PA + 0x80;
    case 0x60: return 0;
    case 0x64: return sizeof(g_ans);
    case 0x68: return (uint32_t)CRB_PA + 0x880;
    case 0x6c: return 0;
    default: EXPECT(!"a register that the driver should not read"); return 0;
    }
}
void sim_wr32(uint64_t at, uint32_t v)
{
    EXPECT(g.crb);
    g.wait = rnd(g.lag);
    switch (at - 0x100000000ull - CRB_PA) {
    case 0x08:
        if (v == 1)
            g.ours = g.fault != NO_LOCALITY;
        else {
            EXPECT(v == 2);
            g.ours = false;
        }
        break;
    case 0x40: EXPECT(v == 1 || v == 2); g.request = v; break;
    case 0x48:
        g.cancel = v;
        if (v)
            g.fault = NONE;   /* it ends the command */
        break;
    case 0x4c: EXPECT(v == 1 && g.ours && g.request == 0 && g.cancel == 0); g.start = 1; break;
    default: EXPECT(!"a register that the driver should not write");
    }
}

/* ---- the tests ---- */

static void on_klog(int level, const char *line)
{
    (void)level;
    snprintf(g_line, sizeof(g_line), "%s", line);
}

static const uint8_t g_aml[] = { 0x5b, 0x82, 0x30, 'T', 'P', 'M', '0', 0x08, '_', 'H', 'I', 'D', 0x0d, 'M', 'S', 'F', 'T', '0',
                                 '1', '0', '1', 0, 0x08, '_', 'C', 'R', 'S', 0x11, 0x11, 0x0a, 0x0e, 0x86, 9, 0, 1, 0, 0, 0,
                                 0x0c, 0, 0x50, 0, 0, 0x79, 0 };

static void dsdt(size_t len)
{
    free(g_dsdt);
    g_dsdt_len = len < 36 ? 36 : len;
    g_dsdt = calloc(1, g_dsdt_len);
    memcpy(g_dsdt, "DSDT", 4);
    memcpy(g_dsdt + 4, &(uint32_t){ (uint32_t)len }, 4);
    if (len > 60)
        memcpy(g_dsdt + 60, g_aml, len - 60 < sizeof(g_aml) ? len - 60 : sizeof(g_aml));
}

static void machine(bool crb, unsigned lag, unsigned burst)
{
    memset(&g, 0, sizeof(g));
    g.crb = crb;
    g.lag = lag;
    g.burst = burst;
    memset(g_table, 0, sizeof(g_table));
    memcpy(g_table, "TPM2", 4);
    g_table[4] = 76;
    if (crb)
        memcpy(g_table + 40, &(uint64_t){ CRB_PA + 0x40 }, 8);
    g_table[48] = crb ? 7 : 6;
    memset(g_fadt, 0, sizeof(g_fadt));
    memcpy(g_fadt, "FACP", 4);
    g_fadt[4] = 148;
    memcpy(g_fadt + 140, &(uint64_t){ 0x7000 }, 8);
    dsdt(60 + sizeof(g_aml));
    g_has_table = 1;
    g_ops = NULL;
    g_line[0] = 0;
}

static void test_absent(void)
{
    machine(true, 1, 1);
    g_has_table = 0;
    tpm_init();
    EXPECT(g_ops == NULL && g_line[0] == 0);
    g_has_table = 1;
    g_table[4] = 51;
    tpm_init();
    EXPECT(g_ops == NULL && strstr(g_line, "cannot reach") != NULL);
    for (unsigned way = 0; way < 16; way++) {
        machine(true, 1, 1);
        g_table[48] = (uint8_t)way;
        if (way != 6 && way != 7) {
            tpm_init();
            EXPECT(g_ops == NULL && strstr(g_line, "cannot reach") != NULL);
        }
    }
    machine(false, 1, 1);
    g.dead = true;
    tpm_init();
    EXPECT(g_ops == NULL && strstr(g_line, "cannot reach") != NULL);
    machine(false, 1, 1);
    g_fadt[4] = 40;
    tpm_init();
    EXPECT(g_ops == NULL);
    machine(false, 4, 8);
    g.fault = TINY_ANSWER;
    tpm_init();
    EXPECT(g_ops == NULL && strstr(g_line, "does not answer") != NULL);
    EXPECT(g_live == 0);
}

static void test_found(void)
{
    for (int crb = 0; crb < 2; crb++) {
        machine(crb, 4, 8);
        tpm_init();
        EXPECT(g_ops != NULL && g.commands == 1);
        EXPECT(strstr(g_line, crb ? "a TPM 2.0 by TES, command buffers" : "a TPM 2.0 by TES, FIFO") != NULL);
        machine(crb, 4, 8);
        g.unstarted = true;
        tpm_init();
        EXPECT(g_ops != NULL && g.commands == 3 && !g.unstarted);
    }
    /* A FADT with only the older field, for the DSDT below 4 GiB. */
    machine(false, 4, 8);
    memset(g_fadt + 140, 0, 8);
    memcpy(g_fadt + 40, &(uint32_t){ 0x7000 }, 4);
    tpm_init();
    EXPECT(g_ops != NULL);
}

static struct file g_file;
static uint8_t g_send[4200], g_back[4200];

static void command(size_t n)
{
    for (size_t i = 0; i < n; i++)
        g_send[i] = (uint8_t)(i * 31 + n);
    g_send[0] = 0x80;
    g_send[1] = 1;
    to32(g_send + 2, (uint32_t)n);
    to32(g_send + 6, 0x20000001);
}

/* One command through the device, and its answer checked. */
static int64_t turn(size_t n)
{
    command(n);
    int64_t put = g_ops->write_file(NULL, &g_file, 0, g_send, n);
    if (put < 0)
        return put;
    EXPECT(put == (int64_t)n);
    int64_t got = g_ops->read_file(NULL, &g_file, 0, g_back, sizeof(g_back));
    EXPECT(got == (int64_t)n && be32(g_back + 2) == n && be32(g_back + 6) == 0);
    for (size_t i = 10; i < n; i++)
        if (g_back[i] != g_send[n - 1 - (i - 10)]) {
            EXPECT(!"the answer's bytes");
            break;
        }
    EXPECT(g_ops->read_file(NULL, &g_file, 0, g_back, 1) == 0);
    EXPECT(!g.ours);
    return put;
}

static void lengths(bool crb, size_t most)
{
    for (unsigned lag = 1; lag <= 5; lag += 2)
        for (unsigned burst = 1; burst <= 64; burst *= 4) {
            machine(crb, lag, burst);
            tpm_init();
            EXPECT(g_ops->open(NULL, &g_file) == 0);
            for (size_t n = 10; n <= most; n += n < 200 ? 1 : 97)
                EXPECT(turn(n) == (int64_t)n);
            EXPECT(turn(most) == (int64_t)most);
            g_ops->release(NULL, &g_file);
        }
    EXPECT(g_live == 0);
}
static void test_fifo(void) { lengths(false, 4096); }
static void test_buffers(void)
{
    lengths(true, 2048);
    machine(true, 1, 1);
    tpm_init();
    EXPECT(g_ops->open(NULL, &g_file) == 0);
    EXPECT(turn(2049) == -E2BIG);   /* more than its buffer */
    EXPECT(turn(100) == 100);
    g_ops->release(NULL, &g_file);
}

static void test_faults(void)
{
    static const struct {
        enum fault fault;
        int fifo, crb;
    } all[] = {
        { NO_LOCALITY, -EBUSY, -EBUSY }, { NO_READY, -ETIMEDOUT, -ETIMEDOUT }, { NO_COUNT, -ETIMEDOUT, 0 },
        { SHORT, -EIO, 0 },              { GREEDY, -EIO, 0 },                  { NO_ANSWER, -ETIMEDOUT, 1 },
        { LONG_ANSWER, -EIO, -EIO },     { TINY_ANSWER, -EIO, -EIO },          { CUT_ANSWER, -EIO, 0 },
        { BROKEN, 0, -EIO },
    };
    for (int crb = 0; crb < 2; crb++) {
        machine(crb, 3, 16);
        tpm_init();
        EXPECT(g_ops->open(NULL, &g_file) == 0);
        for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
            int want = crb ? all[i].crb : all[i].fifo;
            if (want == 0)
                continue;
            g.fault = all[i].fault;
            /* The buffers' chip ends a command that it is told to end, and answers. */
            EXPECT(turn(300) == (want == 1 ? 300 : want));
            EXPECT(!g_lock[0] && !g_lock[1]);
            g.fault = NONE;
            EXPECT(turn(77) == 77);
        }
        g_ops->release(NULL, &g_file);
    }
}

static void test_device(void)
{
    machine(false, 3, 16);
    tpm_init();
    struct file other = { 0 };
    EXPECT(g_ops->open_priv != 0);
    EXPECT(g_ops->open(NULL, &g_file) == 0);
    EXPECT(g_ops->open(NULL, &other) == -EBUSY);
    g_ops->release(NULL, &g_file);
    EXPECT(g_ops->open(NULL, &g_file) == 0);
    unsigned before = g.commands;
    command(40);
    for (size_t n = 0; n < 40; n++)
        EXPECT(g_ops->write_file(NULL, &g_file, 0, g_send, n) == -EINVAL);
    EXPECT(g_ops->write_file(NULL, &g_file, 0, g_send, 4097) == -E2BIG);
    to32(g_send + 2, 9);
    EXPECT(g_ops->write_file(NULL, &g_file, 0, g_send, 40) == -EINVAL);
    EXPECT(g.commands == before && g_ops->read_file(NULL, &g_file, 0, g_back, 10) == 0);
    /* What follows a command in its write is not the command's. */
    command(40);
    EXPECT(g_ops->write_file(NULL, &g_file, 0, g_send, 60) == 60);
    unsigned refused = g_taken;
    EXPECT(g_ops->write_file(NULL, &g_file, 0, g_send, 40) == -EBUSY && g_taken == refused + 1);
    size_t all = 0;
    for (size_t step = 1;; step++) {
        unsigned taken = g_taken;
        int64_t n = g_ops->read_file(NULL, &g_file, 0, g_back + all, step);
        EXPECT(n >= 0 && g_taken == taken + 1);   /* two threads may share the file, and the VFS locks neither */
        if (n <= 0)
            break;
        all += (size_t)n;
    }
    EXPECT(all == 40 && g_back[10] == g_send[39] && g_back[39] == g_send[10]);
    /* An answer begun may be left: the next command takes its place. */
    EXPECT(g_ops->write_file(NULL, &g_file, 0, g_send, 40) == 40);
    EXPECT(g_ops->read_file(NULL, &g_file, 0, g_back, 10) == 10);
    EXPECT(turn(50) == 50);
    g_ops->release(NULL, &g_file);
    EXPECT(g_live == 0);
}

static void test_registers(void)
{
    uint8_t want[32], got[32];
    for (int crb = 0; crb < 2; crb++) {
        machine(crb, 3, 16);
        tpm_init();
        EXPECT(tpm_there());
        for (unsigned i = 0; i < 24; i++) {
            memset(want, (int)i, 32);
            EXPECT(tpm_register(i, got) && memcmp(got, want, 32) == 0);
        }
        g.fault = NO_READY;
        EXPECT(!tpm_register(9, got));
        g.fault = NONE;
        g.unstarted = true;   /* an answer that is an error */
        EXPECT(!tpm_register(9, got));
    }
    EXPECT(g_live == 0);
}

static void test_aml(void)
{
    for (size_t len = 0; len < 60 + sizeof(g_aml) + 20; len++) {
        machine(false, 1, 64);
        dsdt(len);
        g.dead = true;   /* only the search is of interest */
        tpm_init();
    }
    for (unsigned i = 0; i < 20000; i++) {
        machine(false, 1, 64);
        size_t len = 60 + sizeof(g_aml) + rnd(40);
        dsdt(len);
        for (unsigned k = 0; k < 1 + i % 4; k++)
            g_dsdt[36 + rnd((unsigned)len - 36)] = (uint8_t)rnd(256);
        g.dead = true;
        tpm_init();
        EXPECT(g_ops == NULL);
    }
    free(g_dsdt);
    g_dsdt = NULL;
    EXPECT(g_live == 0);
}

int main(void)
{
    static const struct host_test tests[] = {
        { "absent", test_absent }, { "found", test_found },   { "fifo", test_fifo }, { "buffers", test_buffers },
        { "faults", test_faults }, { "device", test_device },
        { "registers", test_registers }, { "aml", test_aml },
    };
    harness_klog_hook = on_klog;
    harness_klog_min = 99;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
