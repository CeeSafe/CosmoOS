/*
 * test_aml.c - Host test of the AML interpreter (drivers/acpi/aml.cee) against a machine of the test's own.
 *
 * "operators" runs tests/host/aml/ops.asl: every operator, with the answers that ACPICA's interpreter gives
 * (tools/aml-cases.py holds the source to those). "limits" are programs that never end, call themselves for ever or
 * ask for too much: each run ends with an error and leaves nothing behind. "hardware" has PCI settings, an address
 * that a method computes, the firmware's lock and an access that is refused. "names" walks the tree and evaluates.
 * "damage" changes bytes of good tables at random and runs what is left. ASan and UBSan.
 */

#include "harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aml/limits.h"
#include "aml/machine.h"
#include "aml/ops.h"
#include "aml/power.h"

/* aml.cee's. */
int aml_reset(bool wide);
int aml_load(const uint8_t *body, uint32_t length);
uint32_t aml_skipped(int *why, uint32_t *name);
int aml_error(uint32_t *at, uint32_t *name);
void aml_counts(uint32_t *names, uint32_t *objects);
uint32_t aml_find(uint32_t scope, const char *path);
uint32_t aml_child(uint32_t n);
uint32_t aml_next(uint32_t n);
uint32_t aml_parent(uint32_t n);
uint32_t aml_name(uint32_t n);
uint32_t aml_node_kind(uint32_t n);
uint32_t aml_evaluate(uint32_t n, const uint64_t *args, uint32_t nargs);
void aml_drop(uint32_t i);
uint32_t aml_kind(uint32_t i);
uint64_t aml_integer(uint32_t i);
const uint8_t *aml_bytes(uint32_t i, size_t *length);
uint32_t aml_element(uint32_t i, size_t k);

enum { E_FORM = -1, E_MISSING = -2, E_TYPE = -3, E_LIMIT = -4, E_RANGE = -5, E_HARDWARE = -6, E_SUPPORT = -7, E_FATAL = -8 };

/* --- the machine --- */

static long g_allocations;
static long g_fail_after = -1;     /* kmalloc's calls until one has no memory; -1 for never */

void *kmalloc(size_t size, unsigned flags);
void kfree(void *p);

void *kmalloc(size_t size, unsigned flags)
{
    EXPECT(size <= 4u << 20);          /* the kernel's most */
    if (g_fail_after == 0)
        return NULL;
    if (g_fail_after > 0)
        g_fail_after--;
    g_allocations++;
    return flags & 1 ? calloc(1, size) : malloc(size);
}

void kfree(void *p)
{
    if (p != NULL)
        g_allocations--;
    free(p);
}

static uint8_t g_memory[0x1000];   /* from 0x100000 */
static uint8_t g_ports[0x100];
static uint8_t g_pci[2][256 * 8][256];   /* bus, device and function, register */
static uint64_t g_time, g_slept, g_tick;
static int g_lock;                 /* taken and not given back */
static unsigned g_locked, g_accesses, g_notes;
static uint64_t g_note;
static bool g_refuse;

static uint8_t *place(uint32_t space, uint64_t a, unsigned n)
{
    if (g_refuse)
        return NULL;
    if (space == 0 && a >= 0x100000 && a + n <= 0x100000 + sizeof(g_memory))
        return &g_memory[a - 0x100000];
    if (space == 1 && a + n <= sizeof(g_ports))
        return &g_ports[a];
    if (space == 2 && (a >> 32) == 0 && ((a >> 20) & 0xff) < 2 && (a & 0xfff) + n <= 256)
        return &g_pci[(a >> 20) & 1][(a >> 12) & 0xff][a & 0xff];
    return NULL;
}

int aml_hw_read(uint32_t space, uint64_t a, uint32_t bits, uint64_t *v)
{
    uint8_t *p = place(space, a, bits / 8);
    g_accesses++;
    EXPECT(bits == 8 || bits == 16 || bits == 32 || bits == 64);
    if (p == NULL)
        return space > 2 ? E_SUPPORT : E_HARDWARE;
    *v = 0;
    memcpy(v, p, bits / 8);
    return 0;
}

int aml_hw_write(uint32_t space, uint64_t a, uint32_t bits, uint64_t v)
{
    uint8_t *p = place(space, a, bits / 8);
    g_accesses++;
    if (p == NULL)
        return E_HARDWARE;
    EXPECT(bits == 64 || v >> bits == 0);
    memcpy(p, &v, bits / 8);
    return 0;
}

void aml_hw_sleep(uint64_t ms) { g_slept += ms; g_time += ms * 10000; }
void aml_hw_stall(uint64_t us) { g_time += us * 10; }
uint64_t aml_hw_time(void) { return g_time += g_tick; }

bool aml_hw_global_lock(bool take)
{
    g_lock += take ? 1 : -1;
    g_locked += take;
    EXPECT(g_lock >= 0);
    return true;
}

void aml_hw_notify(uint32_t node, uint64_t value) { g_notes++; g_note = (uint64_t)node << 32 | value; }

static void machine(void)
{
    memset(g_memory, 0, sizeof(g_memory));
    memset(g_ports, 0, sizeof(g_ports));
    memset(g_pci, 0, sizeof(g_pci));
    g_time = g_slept = 0;
    g_tick = 10;
    g_lock = 0;
    g_locked = g_accesses = g_notes = 0;
    g_refuse = false;
}

static uint64_t number(const char *path)
{
    uint32_t v = aml_evaluate(aml_find(0, path), NULL, 0);
    uint64_t n = aml_integer(v);
    EXPECT(v != 0 && aml_kind(v) == 1);
    aml_drop(v);
    return n;
}

static int error(void)
{
    uint32_t at, name;
    return aml_error(&at, &name);
}

static uint32_t objects(void)
{
    uint32_t n, o;
    aml_counts(&n, &o);
    return o;
}

static uint32_t names(void)
{
    uint32_t n, o;
    aml_counts(&n, &o);
    return n;
}

static void test_operators(void)
{
    int why;
    uint32_t name;
    machine();
    EXPECT(aml_reset(true) == 0);
    EXPECT(aml_load(aml_ops + 36, sizeof(aml_ops) - 36) == 0);
    EXPECT(aml_skipped(&why, &name) == 0);
    uint32_t n = names(), o = 0;
    static const char *const parts[] = { "ARIT", "LOGI", "LOOP", "TEXT", "PACK", "CALL", "REGS", "BUFS", "NAMS", "CONV" };
    for (unsigned i = 0; i < 10; i++) {
        uint32_t v = aml_evaluate(aml_find(0, parts[i]), NULL, 0), at, nm;
        int e = aml_error(&at, &nm);
        if (e != 0)
            printf("  %s: error %d at 0x%x, name %.4s\n", parts[i], e, at, (char *)&nm);
        EXPECT(e == 0 && v != 0);
        aml_drop(v);
    }
    for (int round = 0; round < 3; round++) {
        uint64_t bad = number("\\MAIN");
        if (bad != 0) {
            printf("  %llu checks failed:", (unsigned long long)bad);
            uint32_t last = aml_evaluate(aml_find(0, "LAST"), NULL, 0);
            for (size_t k = 0; k < 8; k++) {
                uint32_t e = aml_element(last, k);
                printf(" %llu", (unsigned long long)aml_integer(e));
                aml_drop(e);
            }
            printf("\n");
            aml_drop(last);
        }
        if (error() != 0) {
            uint32_t at, nm;
            int e = aml_error(&at, &nm);
            printf("  error %d at 0x%x, name %.4s\n", e, at, (char *)&nm);
        }
        EXPECT(bad == 0);
        EXPECT(names() == n);              /* what a method made is gone */
        if (round == 1)
            o = objects();
        if (round == 2)
            EXPECT(objects() == o);
    }
}

static void load(const uint8_t *table, size_t n)
{
    int why;
    uint32_t name;
    machine();
    EXPECT(aml_reset(true) == 0);
    EXPECT(aml_load(table + 36, (uint32_t)n - 36) == 0);
    EXPECT(aml_skipped(&why, &name) == 0);
}
#define LOAD(which) load(aml_##which, sizeof(aml_##which))

/* Every run that has to fail: with which error, in no more than its time, and with nothing left behind. */
static void test_limits(void)
{
    static const struct { const char *path; int error; const char *name; } bad[] = {
        { "EVER", E_LIMIT, "" }, { "SELF", E_LIMIT, "" }, { "NAPS", E_LIMIT, "" }, { "LONG", E_LIMIT, "" },
        { "GROW", E_LIMIT, "" }, { "HUGE", E_LIMIT, "" }, { "MANY", E_LIMIT, "" },
        { "DIVZ", E_RANGE, "" }, { "NONE", E_TYPE, "" }, { "MISS", E_MISSING, "GONE" }, { "MISN", E_MISSING, "LOST" },
        { "PAST", E_RANGE, "" }, { "PASP", E_RANGE, "" }, { "PASR", E_RANGE, "" }, { "KIND", E_TYPE, "" },
        { "FATL", E_FATAL, "" },
    };
    LOAD(limits);
    EXPECT(number("FINE") == 6);
    EXPECT(number("DEEP") == 37);
    uint32_t n = names(), o = objects();
    long a = g_allocations;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        for (int round = 0; round < 2; round++) {
            uint32_t at = 0, name = 0;
            uint64_t slept = g_slept;
            uint32_t v = aml_evaluate(aml_find(0, bad[i].path), NULL, 0);
            int e = aml_error(&at, &name);
            if (v != 0 || e != bad[i].error || (bad[i].name[0] != 0 && memcmp(&name, bad[i].name, 4) != 0))
                printf("  %s: %u, error %d, name %.4s\n", bad[i].path, v, e, (char *)&name);
            EXPECT(v == 0 && e == bad[i].error);
            EXPECT(bad[i].name[0] == 0 || memcmp(&name, bad[i].name, 4) == 0);
            EXPECT(g_slept - slept <= 10000);
            EXPECT(names() == n);
            if (round == 1)
                EXPECT(objects() == o);
            o = objects();
            EXPECT(number("FINE") == 7 + i * 2 + (size_t)round);   /* and the next one runs */
        }
    }
    EXPECT(g_allocations <= a + 140);      /* the pools' own, which stay */
    aml_drop(aml_evaluate(aml_find(0, "RING"), NULL, 0));
    /* No memory at every moment that asks for some. */
    int through = 0;
    for (long k = 0; k < 200 && !through; k++) {
        g_fail_after = k;
        uint32_t v = aml_evaluate(aml_find(0, "FINE"), NULL, 0);
        through = v != 0;
        EXPECT(v != 0 || error() == E_LIMIT);
        aml_drop(v);
        g_fail_after = -1;
    }
    EXPECT(through);
    for (long k = 0; k < 400; k++) {
        g_fail_after = k;
        int e = aml_reset(true);
        if (e == 0)
            e = aml_load(aml_ops + 36, sizeof(aml_ops) - 36);
        g_fail_after = -1;
        if (e == 0)
            aml_drop(aml_evaluate(aml_find(0, "MAIN"), NULL, 0));
    }
    aml_reset(true);
    EXPECT(g_allocations <= 3);            /* the pools' first pieces, and _OS's text */
}

/* Two tables, and a device's start and end that write to a port. */
static void test_power(void)
{
    LOAD(machine);
    EXPECT(aml_load(aml_power + 36, sizeof(aml_power) - 36) == 0);
    EXPECT(aml_find(0, "_SB.PCI0") != 0 && aml_find(0, "_SB.AAB0.AAC0._INI") != 0);
    EXPECT(number("_SB.AAA0._STA") == 15 && number("_SB.AAB0._STA") == 0 && number("UPS") == 0);
    unsigned before = g_accesses;
    aml_drop(aml_evaluate(aml_find(0, "_SB.AAA0._INI"), NULL, 0));
    EXPECT(error() == E_HARDWARE && g_accesses == before + 1);   /* no such port here */
    EXPECT(number("UPS") == 7);
}

static uint64_t element_number(uint32_t v, size_t k)
{
    uint32_t e = aml_element(v, k);
    uint64_t n = aml_integer(e);
    aml_drop(e);
    return n;
}

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static void run(const char *path, int want)
{
    uint32_t v = aml_evaluate(aml_find(0, path), NULL, 0);
    int e = error();
    if (e != want)
        printf("  %s: error %d\n", path, e);
    EXPECT(e == want);
    aml_drop(v);
}

static void test_hardware(void)
{
    LOAD(machine);
    put32(&g_pci[0][0][0x40], 0x89abcdef);
    uint8_t *lpc = g_pci[0][0x1f << 3 | 2], *nic = g_pci[1][3 << 3 | 1];
    lpc[0x60] = 0x0a;
    lpc[0x62] = 0x5f;                      /* its lower half is nobody's, and stays */
    lpc[0x63] = 0x12;
    lpc[0x70] = 0x34;
    lpc[0x71] = 0x12;
    g_pci[0][2 << 3][0x19] = 1;            /* the bridge's bus */
    put32(nic, 0x15218086);
    uint32_t v = aml_evaluate(aml_find(0, "GETS"), NULL, 0);
    EXPECT(error() == 0);
    static const uint64_t want[] = { 0x89abcdef, 0x0a, 0x125, 0x1234, 0x8086, 0x1521 };
    for (size_t k = 0; k < 6; k++)
        EXPECT(element_number(v, k) == want[k]);
    aml_drop(v);

    memset(&g_memory[0x200], 0xee, 0x20);
    g_ports[0x81] = 0;
    g_ports[0x82] = 0xff;
    run("SETS", 0);
    EXPECT(lpc[0x61] == 0x0b && lpc[0x62] == 0xcf && lpc[0x63] == 0xab);
    EXPECT(nic[2] == 0x34 && nic[3] == 0x12 && nic[0] == 0x86);
    static const uint8_t mem[] = { 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0xbc, 0xea, 0xee, 0xee };
    EXPECT(memcmp(&g_memory[0x200], mem, sizeof(mem)) == 0);
    EXPECT(g_memory[0x1ff] == 0 && g_memory[0x210] == 0xee);
    EXPECT(g_ports[0x80] == 0x55 && g_ports[0x81] == 0xfa && g_ports[0x82] == 0x02);
    EXPECT(g_locked == 2 && g_lock == 0);  /* the two fields that say Lock */

    run("WAKE", 0);
    EXPECT(g_notes == 1 && g_note == ((uint64_t)aml_find(0, "\\_SB.PCI0.LPC0") << 32 | 0x80));
    run("NOEC", E_SUPPORT);
    run("WALR", E_HARDWARE);
    run("GLCK", 0);
    EXPECT(g_lock == 0);
    run("LEFT", 0);                        /* kept by a method that ends: given back for it */
    EXPECT(g_lock == 0);
    g_refuse = true;
    run("GLCK", E_HARDWARE);
    EXPECT(g_lock == 0);
    g_refuse = false;

    uint64_t arg[2] = { 0x4321, 1 };
    g_slept = 0;
    v = aml_evaluate(aml_find(0, "NAPS"), arg, 1);
    EXPECT(aml_integer(v) == 0x4321 && g_slept == 100);
    aml_drop(v);
    arg[0] = 2;
    aml_drop(aml_evaluate(aml_find(0, "\\_SB.PCI0._REG"), arg, 2));
    EXPECT(number("REGS") == 0x201);
}

static void test_names(void)
{
    LOAD(machine);
    uint32_t sb = aml_find(0, "\\_SB"), pci = aml_find(0, "\\_SB.PCI0"), lpc = aml_find(pci, "LPC0");
    EXPECT(sb != 0 && pci != 0 && lpc != 0);
    EXPECT(aml_find(0, "_SB.PCI0.LPC0") == lpc && aml_find(lpc, "^LPC0") == lpc && aml_find(lpc, "BRG0") != 0);
    EXPECT(aml_find(lpc, "_SB") == sb && aml_find(lpc, "\\") == aml_find(0, "\\"));
    EXPECT(aml_find(0, "PCI0") == 0 && aml_find(0, "_SB.PCI0.LPC0.NONE") == 0 && aml_find(0, "") != 0);
    EXPECT(aml_find(0, "TOOLONG") == 0 && aml_find(0, "_SB..PCI0") == 0 && aml_find(0, "_SB.") == sb);
    (void)aml_find(0, "\\^^^^");
    EXPECT(aml_parent(lpc) == pci && aml_parent(pci) == sb);
    uint32_t name = aml_name(lpc);
    EXPECT(memcmp(&name, "LPC0", 4) == 0 && aml_node_kind(lpc) == 6);
    unsigned devices = 0;
    for (uint32_t c = aml_child(pci); c != 0; c = aml_next(c))
        devices += aml_node_kind(c) == 6;
    EXPECT(devices == 2);
    EXPECT(aml_evaluate(0, NULL, 0) == 0 && error() == E_MISSING);
    uint32_t v = aml_evaluate(aml_find(pci, "_HID"), NULL, 0);
    EXPECT(aml_integer(v) == 0x080ad041);
    aml_drop(v);
    v = aml_evaluate(aml_find(0, "_OS"), NULL, 0);
    size_t n = 0;
    EXPECT(aml_kind(v) == 2 && memcmp(aml_bytes(v, &n), "Microsoft Windows NT", 20) == 0 && n == 20);
    aml_drop(v);
}

/* A register of no bits, first in its region: iasl makes none, a damaged table can. It reads as zero, a
   store to it writes nothing, and the one after it is whole. */
static void test_no_bits(void)
{
    static const uint8_t table[] = {
        0x5b, 0x80, 'R', 'E', 'G', '_', 0x00, 0x0c, 0x00, 0x00, 0x10, 0x00, 0x0a, 0x10,     /* OperationRegion */
        0x5b, 0x81, 0x10, 'R', 'E', 'G', '_', 0x00, 'Z', 'E', 'R', 'O', 0x00, 'O', 'N', 'E', '_', 0x08,
        0x14, 0x12, 'P', 'U', 'T', 'Z', 0x00, 0x70, 0x0a, 0x05, 'Z', 'E', 'R', 'O', 0xa4, 'Z', 'E', 'R', 'O',
    };
    machine();
    EXPECT(aml_reset(true) == 0);
    EXPECT(aml_load(table, sizeof(table)) == 0);
    g_memory[0] = 0x5a;
    EXPECT(number("ZERO") == 0 && error() == 0);
    EXPECT(number("PUTZ") == 0 && error() == 0);
    EXPECT(number("ONE_") == 0x5a && g_memory[0] == 0x5a);
}

static uint32_t g_seed;
static uint32_t dice(uint32_t most)
{
    g_seed = g_seed * 1103515245u + 12345u;
    return (g_seed >> 8) % most;
}

/* Good tables with some bytes changed, or cut short: nothing that is left may hurt, or hold a lock. */
static void test_damage(void)
{
    static uint8_t copy[sizeof(aml_ops)];
    static const struct { const uint8_t *table; size_t n; const char *methods[14]; } from[] = {
        { aml_ops, sizeof(aml_ops), { "ARIT", "LOGI", "LOOP", "TEXT", "PACK", "CALL", "REGS", "BUFS", "NAMS", "CONV" } },
        { aml_limits, sizeof(aml_limits), { "FINE", "PAST", "PASR", "RING", "MISS", "KIND" } },
        { aml_machine, sizeof(aml_machine), { "GETS", "SETS", "WAKE", "GLCK", "LEFT", "_SB.PCI0._REG" } },
    };
    const char *more = getenv("AML_DAMAGE");
    unsigned rounds = more != NULL ? (unsigned)atoi(more) : 600, loaded = 0;
    const char *seed = getenv("AML_SEED");
    g_seed = seed != NULL ? (uint32_t)atoi(seed) : 1;
    for (unsigned i = 0; i < rounds; i++) {
        unsigned w = i % 3;
        size_t n = from[w].n - 36;
        memcpy(copy, from[w].table + 36, n);
        for (unsigned k = 1 + dice(4); k != 0; k--)
            copy[dice((uint32_t)n)] = (uint8_t)(dice(3) == 0 ? dice(16) : dice(256));
        if (dice(8) == 0)
            n = dice((uint32_t)n);
        /* Memory of just its size, so a read past its end is seen. */
        uint8_t *body = malloc(n + 1);
        memcpy(body, copy, n);
        machine();
        g_tick = 20000000;                 /* a run without an end is over soon */
        aml_reset(dice(2));
        loaded += aml_load(body, (uint32_t)n) == 0;
        EXPECT(g_lock == 0);
        for (unsigned m = 0; m < 14 && from[w].methods[m] != NULL; m++) {
            uint32_t v = aml_evaluate(aml_find(0, from[w].methods[m]), NULL, 0);
            for (size_t k = 0; k < 9; k++)
                aml_drop(aml_element(v, k));
            aml_drop(v);
            EXPECT(g_lock == 0);
        }
        aml_reset(true);
        EXPECT(g_allocations <= 3);
        free(body);
    }
    if (more != NULL)
        printf("  %u of %u loaded to their end\n", loaded, rounds);
}

/* Terms by hand, without a table's header: what iasl would not write. */
static size_t put(uint8_t *to, size_t at, const void *from, size_t n)
{
    memcpy(to + at, from, n);
    return at + n;
}

/* What a table can make a field's access ask for in turn, until the kernel's stack is used up: a device's address that
 * is a field in that device's own settings, and a bank's register that is itself in a bank, and so on. */
static void test_nesting(void)
{
    /* Device(DEVX) { OperationRegion(REGN, PCI_Config, 0, 0xFF) Field(REGN, DWordAcc) { _ADR, 32 } } */
    static const uint8_t own[] = "\x5b\x82\x1c" "DEVX" "\x5b\x80" "REGN" "\x02\x00\x0a\xff"
                                 "\x5b\x81\x0b" "REGN" "\x03" "_ADR" "\x20";
    machine();
    EXPECT(aml_reset(true) == 0);
    EXPECT(aml_load(own, sizeof(own) - 1) == 0);
    uint32_t o = objects();
    for (int round = 0; round < 2; round++) {       /* the second says that the first left no count behind */
        EXPECT(aml_evaluate(aml_find(0, "DEVX._ADR"), NULL, 0) == 0 && error() == E_LIMIT);
        EXPECT(objects() == o && g_accesses == 0);
    }

    /* The same field where the device above says its address by a method, which is one more level, and has an end. */
    static const uint8_t above[] = "\x5b\x82\x29" "DEVY" "\x14\x0c" "_ADR" "\x00\xa4\x0c\x00\x00\x02\x00"
                                   "\x5b\x80" "REGN" "\x02\x00\x0a\xff" "\x5b\x81\x0b" "REGN" "\x03" "VALU" "\x20";
    machine();
    EXPECT(aml_reset(true) == 0);
    EXPECT(aml_load(above, sizeof(above) - 1) == 0);
    memcpy(g_pci[0][2 * 8], "\x86\x80\x34\x12", 4);
    EXPECT(number("DEVY.VALU") == 0x12348086);

    /* OperationRegion(REGN, SystemMemory, 0x100000, 0x10) Field(REGN, ByteAcc) { B000, 8 }, then
     * BankField(REGN, B000, 0, ByteAcc) { B001, 8 }, BankField(REGN, B001, 0, ByteAcc) { B002, 8 }... */
    enum { BANKS = 9 };
    uint8_t banks[64 + BANKS * 20];
    size_t n = put(banks, 0, "\x5b\x80" "REGN" "\x00\x0c\x00\x00\x10\x00\x0a\x10" "\x5b\x81\x0b" "REGN" "\x01" "B000" "\x08", 28);
    for (int k = 1; k < BANKS; k++) {
        char was[5], is[5];
        snprintf(was, sizeof(was), "B%03d", k - 1);
        snprintf(is, sizeof(is), "B%03d", k);
        n = put(banks, n, "\x5b\x87\x11" "REGN", 7);
        n = put(banks, n, was, 4);
        n = put(banks, n, "\x0a\x00\x01", 3);
        n = put(banks, n, is, 4);
        n = put(banks, n, "\x08", 1);
    }
    machine();
    EXPECT(aml_reset(true) == 0);
    EXPECT(aml_load(banks, (uint32_t)n) == 0);
    g_memory[0] = 0;
    EXPECT(number("B003") == 0);
    unsigned was = g_accesses;
    EXPECT(aml_evaluate(aml_find(0, "B008"), NULL, 0) == 0 && error() == E_LIMIT);
    EXPECT(g_accesses == was);                      /* refused on the way in, not after the whole chain */
    aml_reset(true);
}

static const struct host_test tests[] = {
    { "aml operators", test_operators },
    { "aml limits", test_limits },
    { "aml hardware", test_hardware },
    { "aml names", test_names },
    { "aml two tables", test_power },
    { "aml a register of no bits", test_no_bits },
    { "aml nesting", test_nesting },
    { "aml damage", test_damage },
};

/* test_aml TABLE PATH...: evaluates methods of a compiled table and says what they answer, for a look by hand. */
static void show(uint32_t v, int depth)
{
    size_t n = 0;
    const uint8_t *b;
    switch (aml_kind(v)) {
    case 1:
        printf("%*s0x%llx\n", depth * 2, "", (unsigned long long)aml_integer(v));
        break;
    case 2:
        b = aml_bytes(v, &n);
        printf("%*s\"%.*s\"\n", depth * 2, "", (int)n, (const char *)b);
        break;
    case 3:
        b = aml_bytes(v, &n);
        printf("%*sbuffer of %zu:", depth * 2, "", n);
        for (size_t i = 0; i < n; i++)
            printf(" %02x", b[i]);
        printf("\n");
        break;
    case 4:
        (void)aml_bytes(v, &n);
        printf("%*spackage of %zu\n", depth * 2, "", n);
        for (size_t i = 0; i < n; i++) {
            uint32_t e = aml_element(v, i);
            show(e, depth + 1);
            aml_drop(e);
        }
        break;
    default:
        printf("%*skind %u\n", depth * 2, "", aml_kind(v));
    }
}

static int by_hand(int argc, char **argv)
{
    static uint8_t table[1 << 20];
    FILE *f = fopen(argv[1], "rb");
    size_t n = f != NULL ? fread(table, 1, sizeof(table), f) : 0;
    uint32_t at, name;
    int why;
    if (n < 36)
        return 1;
    fclose(f);
    machine();
    aml_reset(table[8] >= 2);
    int e = aml_load(table + 36, (uint32_t)n - 36);
    uint32_t skipped = aml_skipped(&why, &name);
    printf("load %d, %u names, %u terms passed over (%d, %.4s)\n", e, names(), skipped, why, (char *)&name);
    for (int i = 2; i < argc; i++) {
        uint32_t v = aml_evaluate(aml_find(0, argv[i]), NULL, 0);
        e = aml_error(&at, &name);
        printf("%s: ", argv[i]);
        if (e != 0)
            printf("error %d at 0x%x, name %.4s\n", e, at, (char *)&name);
        else
            show(v, 0);
        aml_drop(v);
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1)
        return by_hand(argc, argv);
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
