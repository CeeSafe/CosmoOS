/*
 * test_acpi.c - Host test of the ACPI table walker's decoders
 * (drivers/acpi/acpi_parse; roadmap 2.0 SA5, the virtq/USB/ACPI family):
 * a recorded digest over seeded firmware tables -- RSDPs of both
 * revisions with right and wrong signatures and checksums, root tables of
 * both widths, and MADTs of every entry type this kernel reads (and some
 * it does not) at every length around each type's own, past the limits
 * of CPUs and IOAPICs, short, and stopped by an entry whose length is
 * wrong. Every result is a line; the lines' FNV-1a digest is recorded
 * below. The C gave it (2026-11-01), and the CeeSafe that replaced it
 * gives the same. ACPI_DUMP=1 prints the lines; ACPI_BENCH=1 times the
 * MADT decoder. ASan and UBSan.
 */

#include "harness.h"

#include "acpi_internal.h"
#include <kernel/acpi_sleep_types.h>

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ROUNDS 20000
#define SEED 0xC05F5FA2026B0006ull
/* The digest of the C decoders (acpi_parse.c, 2026-11-01). */
#define ACPI_DIGEST 0x117ff5b066c8c9abull

static uint64_t g_rng;
static uint64_t g_digest;
static bool g_dump;

static uint64_t next(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

static void emit(const char *line, int n)
{
    EXPECT(n > 0 && n < 512);
    for (int i = 0; i < n; i++) {
        g_digest ^= (uint8_t)line[i];
        g_digest *= 0x100000001b3ull;
    }
    g_digest ^= '\n';
    g_digest *= 0x100000001b3ull;
    if (g_dump)
        printf("%s\n", line);
}

static void fill(uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        b[i] = (uint8_t)next();
}

/* Make `b[at]` the byte that brings `n` bytes' sum to zero. */
static void seal(uint8_t *b, size_t n, size_t at)
{
    b[at] = 0;
    uint8_t s = 0;
    for (size_t i = 0; i < n; i++)
        s = (uint8_t)(s + b[i]);
    b[at] = (uint8_t)-s;
}

static void run_rsdp(void)
{
    _Alignas(8) uint8_t b[sizeof(struct acpi_rsdp)];
    struct acpi_rsdp *r = (struct acpi_rsdp *)b;
    fill(b, sizeof(b));
    if (next() % 8)
        memcpy(r->signature, "RSD PTR ", 8);
    r->revision = (uint8_t)(next() % 2 ? 2 : next() % 4);
    if (next() % 4 == 0)
        r->xsdt_address = 0;
    static const uint32_t lens[] = { 0, 19, 20, 21, 35, 36, 37, 0xffffffffu };
    r->length = next() % 2 ? 36 : lens[next() % 8];
    if (next() % 4)
        seal(b, 20, offsetof(struct acpi_rsdp, checksum));
    if (next() % 4) {
        size_t n = r->length < sizeof(*r) ? r->length : sizeof(*r);
        if (n > 20)   /* past the first checksum: the extended one makes it zero */
            seal(b, n, offsetof(struct acpi_rsdp, ext_checksum));
    }
    paddr_t root = 0xa5a5a5a5a5a5a5a5ull;
    unsigned width = 0xa5;
    int v = acpi_rsdp_decode(r, &root, &width);
    char line[128];
    int n = snprintf(line, sizeof(line), "p%d %016llx %u %02x", v, v == 0 ? (unsigned long long)root : 0ull,
                     v == 0 ? width : 0, acpi_checksum(b, next() % (sizeof(b) + 1)));
    emit(line, n);
}

static void run_root(void)
{
    _Alignas(8) static uint8_t b[36 + 8 * 40 + 8];
    struct acpi_sdt_header *h = (struct acpi_sdt_header *)b;
    fill(b, sizeof(b));
    for (size_t i = 36; i < sizeof(b); i++)
        if (next() % 4 == 0)
            b[i] = 0;   /* now and then a zero address */
    unsigned width = next() % 2 ? 8 : 4;
    h->length = (uint32_t)(36 + next() % (sizeof(b) - 36 + 1));
    size_t count = acpi_root_count(h, width);
    char line[128];
    int n = snprintf(line, sizeof(line), "t%u %zu", width, count);
    emit(line, n);
    uint64_t hash = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < count; i++)
        hash = (hash ^ acpi_root_entry(h, width, i)) * 0x100000001b3ull;
    n = snprintf(line, sizeof(line), " %016llx", (unsigned long long)hash);
    emit(line, n);
}

#define MADT_MAX 2048u

/* One MADT entry of a type this kernel reads (or not), its length its
 * type's own most of the time; false when it would not fit. */
static bool madt_entry(uint8_t *b, unsigned *off)
{
    static const struct { uint8_t type, len; } kinds[] = {
        { 0, 8 }, { 1, 12 }, { 2, 10 }, { 5, 12 }, { 9, 16 }, { 11, 80 }, { 11, 76 },
        { 12, 24 }, { 13, 24 }, { 14, 16 }, { 15, 20 }, { 3, 8 }, { 4, 6 }, { 0x7f, 12 },
    };
    unsigned k = (unsigned)(next() % (sizeof(kinds) / sizeof(kinds[0])));
    unsigned len = kinds[k].len;
    switch (next() % 16) {
    case 0: len = len - 1; break;
    case 1: len = len + 1 + (unsigned)(next() % 8); break;
    case 2: len = (unsigned)(next() % 256); break;
    default: break;
    }
    if (*off + (len < 2 ? 2 : len) > MADT_MAX)
        return false;
    fill(b + *off, len < 2 ? 2 : len);
    b[*off] = kinds[k].type;
    b[*off + 1] = (uint8_t)len;
    if (kinds[k].type == 0 || kinds[k].type == 9 || kinds[k].type == 11) {
        /* CPUs enabled or online-capable most of the time (flags at 4, 8 or 12) */
        unsigned at = kinds[k].type == 0 ? 4 : kinds[k].type == 9 ? 8 : 12;
        if (at + 4 <= len && next() % 4)
            b[*off + at] |= 1;
    }
    *off += len < 2 ? 2 : len;
    return true;
}

static uint64_t state_hash(const struct acpi_madt_state *st)
{
    uint64_t h = 0xcbf29ce484222325ull;
#define MIX(v) (h = (h ^ (uint64_t)(v)) * 0x100000001b3ull)
    MIX(st->lapic_base);
    MIX(st->cpu_count);
    for (size_t i = 0; i < st->cpu_count && i < ACPI_MAX_CPUS; i++) {
        MIX(st->cpus[i].apic_id);
        MIX(st->cpus[i].acpi_id);
        MIX(st->cpus[i].x2apic);
    }
    MIX(st->ioapic_count);
    for (size_t i = 0; i < st->ioapic_count && i < ACPI_MAX_IOAPICS; i++) {
        MIX(st->ioapics[i].id);
        MIX(st->ioapics[i].address);
        MIX(st->ioapics[i].gsi_base);
    }
    MIX(st->override_count);
    for (size_t i = 0; i < st->override_count && i < ACPI_MAX_OVERRIDES; i++) {
        MIX(st->overrides[i].bus);
        MIX(st->overrides[i].source);
        MIX(st->overrides[i].gsi);
        MIX(st->overrides[i].flags);
    }
    const struct acpi_gic *g = &st->gic;
    MIX(g->version);
    MIX(g->gicd_base);
    MIX(g->gicc_base);
    MIX(g->v2m_base);
    MIX(g->v2m_spi_base);
    MIX(g->v2m_spi_count);
    MIX(g->gicr_base);
    MIX(g->gicr_length);
    MIX(g->gicc_gicr_base);
    MIX(g->its_base);
    MIX(g->its_id);
    MIX(g->gicv_base);
    MIX(g->gich_base);
    MIX(g->maint_gsiv);
#undef MIX
    return h;
}

static void gen_madt(uint8_t *b)
{
    memset(b, 0, MADT_MAX);
    unsigned off = sizeof(struct acpi_madt);
    fill(b, off);
    unsigned r = (unsigned)(next() % 8);
    unsigned n = (unsigned)(r < 2 ? 60 + next() % 20 : r == 2 ? 6 + next() % 8 : next() % 24);
    for (unsigned i = 0; i < n; i++) {
        if (r < 3) {   /* past 64 CPUs (LAPIC entries, enabled), or past 8 IOAPICs, now and then */
            unsigned len = r < 2 ? 8 : 12;
            if (off + len > MADT_MAX)
                break;
            fill(b + off, len);
            b[off] = r < 2 ? 0 : 1;
            b[off + 1] = (uint8_t)len;
            b[off + 4] |= 1;
            off += len;
        } else if (!madt_entry(b, &off)) {
            break;
        }
    }
    struct acpi_madt *m = (struct acpi_madt *)b;
    unsigned len = off;
    switch (next() % 16) {
    case 0: len = (unsigned)(next() % 44); break;   /* shorter than its fixed fields */
    case 1: len = off - (unsigned)(next() % 8); break;
    default: break;
    }
    m->hdr.length = len;
}

static void run_madt(void)
{
    _Alignas(8) static uint8_t b[MADT_MAX];
    gen_madt(b);
    static struct acpi_madt_state st;
    memset(&st, 0, sizeof(st));
    acpi_madt_decode((const struct acpi_madt *)b, &st);
    char line[256];
    int n = snprintf(line, sizeof(line), "m%d %d %u %u %u %d %016llx", st.too_short, st.stopped, st.bad_entry_len,
                     st.extra_cpus, st.extra_ioapics, st.gic_present, (unsigned long long)state_hash(&st));
    emit(line, n);
}

static void test_digest(void)
{
    g_dump = getenv("ACPI_DUMP") != NULL;
    g_digest = 0xcbf29ce484222325ull;
    g_rng = SEED;
    for (unsigned r = 0; r < ROUNDS; r++) {
        run_rsdp();
        run_root();
        run_madt();
    }
    printf("  acpi digest 0x%016llx over %u rounds\n", (unsigned long long)g_digest, ROUNDS);
    EXPECT(g_digest == ACPI_DIGEST);
}

/* QEMU q35's MADT, as the boot log describes it: a LAPIC, an IOAPIC at
 * 0xfec00000 and five overrides. */
static void test_q35(void)
{
    _Alignas(8) static uint8_t b[256];
    memset(b, 0, sizeof(b));
    unsigned off = sizeof(struct acpi_madt);
    struct acpi_madt *m = (struct acpi_madt *)b;
    memcpy(m->hdr.signature, "APIC", 4);
    m->lapic_address = 0xfee00000u;
    static const uint8_t lapic[] = { 0, 8, 0, 0, 1, 0, 0, 0 };
    memcpy(b + off, lapic, sizeof(lapic));
    off += sizeof(lapic);
    static const uint8_t ioapic[] = { 1, 12, 0, 0, 0x00, 0x00, 0xc0, 0xfe, 0, 0, 0, 0 };
    memcpy(b + off, ioapic, sizeof(ioapic));
    off += sizeof(ioapic);
    static const uint8_t isos[5] = { 0, 5, 9, 10, 11 };
    for (unsigned i = 0; i < 5; i++) {
        uint8_t iso[10] = { 2, 10, 0, isos[i], i == 0 ? 2 : isos[i], 0, 0, 0, i == 2 ? 0x0d : 0, 0 };
        memcpy(b + off, iso, sizeof(iso));
        off += sizeof(iso);
    }
    m->hdr.length = off;
    static struct acpi_madt_state st;
    memset(&st, 0, sizeof(st));
    acpi_madt_decode(m, &st);
    EXPECT(!st.too_short && !st.stopped && st.lapic_base == 0xfee00000u);
    EXPECT(st.cpu_count == 1 && st.cpus[0].apic_id == 0 && !st.cpus[0].x2apic);
    EXPECT(st.ioapic_count == 1 && st.ioapics[0].address == 0xfec00000u);
    EXPECT(st.override_count == 5 && st.overrides[0].gsi == 2 && st.overrides[2].flags == 0x0d);
    EXPECT(!st.gic_present);
}

static volatile uint64_t g_sink;

/* ACPI_BENCH=1: the MADT decoder alone on 500 tables made beforehand (best of 15). */
static int bench(void)
{
    enum { N = 500 };
    uint8_t *bs = aligned_alloc(8, (size_t)N * MADT_MAX);
    struct acpi_madt_state *st = malloc(sizeof(*st));
    if (bs == NULL || st == NULL)
        return 1;
    g_rng = SEED;
    for (unsigned i = 0; i < N; i++)
        gen_madt(bs + (size_t)i * MADT_MAX);
    double best = 1e30;
    for (int run = 0; run < 15; run++) {
        struct timespec t0, t1;
        uint64_t acc = 0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (unsigned i = 0; i < N; i++) {
            memset(st, 0, sizeof(*st));
            acpi_madt_decode((const struct acpi_madt *)(bs + (size_t)i * MADT_MAX), st);
            acc += st->cpu_count + st->gic.gicd_base;
        }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        g_sink += acc;
        double ns = (double)(t1.tv_sec - t0.tv_sec) * 1e9 + (double)(t1.tv_nsec - t0.tv_nsec);
        if (ns < best)
            best = ns;
    }
    printf("acpi bench: %.2f ns per MADT (best of 15 runs of %u)\n", best / N, N);
    free(bs);
    free(st);
    return 0;
}

/* acpi_sleep.cee maps tables and reads the OEM id at boot; the decoders under test do neither. */
const void *acpi_map(paddr_t pa, size_t len)
{
    (void)pa;
    (void)len;
    return NULL;
}

bool acpi_rsdp_oem(char out[7])
{
    memcpy(out, "BOCHS ", 7);
    return true;
}

static void put32(uint8_t *b, size_t at, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        b[at + i] = (uint8_t)(v >> (8 * i));
}

/* Q35's FADT: PM1a at 0x600 (status and enable) and 0x604 (control), GPE0 at 0x620, SMI_CMD 0xb2 with 2 for ACPI
 * mode. `len` 116 is ACPI 1.0's, 244 one with the extended addresses (zero here unless a case sets them). */
static void make_fadt(uint8_t *b, size_t len)
{
    memset(b, 0, len);
    memcpy(b, "FACP", 4);
    put32(b, 4, (uint32_t)len);
    put32(b, 48, 0xb2);
    b[52] = 2;
    put32(b, 56, 0x600);
    put32(b, 64, 0x604);
    put32(b, 80, 0x620);
    b[88] = 4;
    b[92] = 16;
}

/* The decoder over exactly `n` bytes of AML behind a header, so that ASan sees a read past them. */
static bool s5(const uint8_t *fadt, size_t fadt_len, const uint8_t *aml, size_t n, struct acpi_soft_off *s)
{
    uint8_t *t = malloc(36 + n), *f = malloc(fadt_len);
    memset(t, 0, 36);
    memcpy(t + 36, aml, n);
    memcpy(f, fadt, fadt_len);
    memset(s, 0, sizeof(*s));
    bool ok = acpi_soft_off_decode(f, fadt_len, t, 36 + n, s);
    EXPECT(ok == s->usable);
    free(t);
    free(f);
    return ok;
}

static void test_soft_off(void)
{
    static const struct {
        const char *what;
        uint8_t aml[24];
        uint8_t n;
        bool ok;
        uint8_t a, b;
    } cases[] = {
        { "QEMU: four zeros", { 0x5b, 0x08, '_', 'S', '5', '_', 0x12, 6, 4, 0, 0, 0, 0 }, 13, true, 0, 0 },
        { "bytes", { 0x00, 0x08, '_', 'S', '5', '_', 0x12, 8, 4, 0x0a, 5, 0x0a, 6, 0, 0 }, 15, true, 5, 6 },
        { "rooted", { 0x08, '\\', '_', 'S', '5', '_', 0x12, 8, 4, 0x0a, 7, 0x0a, 7, 0, 0 }, 15, true, 7, 7 },
        { "a two-byte length", { 0, 0x08, '_', 'S', '5', '_', 0x12, 0x47, 0, 2, 0x0a, 5, 1, 0 }, 14, true, 5, 1 },
        { "one word for both", { 0, 0x08, '_', 'S', '5', '_', 0x12, 5, 1, 0x0b, 5, 4 }, 12, true, 5, 4 },
        { "one and ones", { 0, 0x08, '_', 'S', '5', '_', 0x12, 4, 2, 1, 0xff }, 11, true, 1, 7 },
        { "a reference comes first", { 0x08, '_', 'S', '5', '_', 0x10, 0x08, '_', 'S', '5', '_', 0x12, 4, 2, 1, 0 }, 16,
          true, 1, 0 },
        { "elements that are names", { 0, 0x08, '_', 'S', '5', '_', 0x12, 10, 2, 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H' },
          17, false, 0, 0 },
        { "a method", { 0, 0x14, 9, '_', 'S', '5', '_', 0, 0xa4, 0x12, 4, 2, 0, 0 }, 14, false, 0, 0 },
        { "not a definition", { 0, 0x70, '_', 'S', '5', '_', 0x12, 4, 2, 0, 0 }, 11, false, 0, 0 },
        { "an empty package", { 0, 0x08, '_', 'S', '5', '_', 0x12, 2, 0, 0, 0 }, 11, false, 0, 0 },
        { "a length past the table", { 0, 0x08, '_', 'S', '5', '_', 0x12, 9, 4, 0, 0, 0, 0 }, 13, false, 0, 0 },
        { "\\_S4_", { 0, 0x08, '_', 'S', '4', '_', 0x12, 6, 4, 0, 0, 0, 0 }, 13, false, 0, 0 },
    };
    uint8_t fadt[244];
    struct acpi_soft_off s;
    make_fadt(fadt, 116);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool ok = s5(fadt, 116, cases[i].aml, cases[i].n, &s);
        if (ok != cases[i].ok || (ok && (s.type_a != cases[i].a || s.type_b != cases[i].b)))
            printf("soft off: %s: %d %u %u\n", cases[i].what, ok, s.type_a, s.type_b);
        EXPECT(ok == cases[i].ok);
        EXPECT(!ok || (s.type_a == cases[i].a && s.type_b == cases[i].b));
        /* Cut anywhere, it is read whole or not at all, and never past its end. */
        for (size_t n = 0; n < cases[i].n; n++) {
            bool cut = s5(fadt, 116, cases[i].aml, n, &s);
            EXPECT(!cut || (cases[i].ok && s.type_a == cases[i].a && s.type_b == cases[i].b));
        }
    }

    const uint8_t *q = cases[0].aml;
    EXPECT(s5(fadt, 116, q, 13, &s));
    EXPECT(s.pm1a_control == 0x604 && s.pm1b_control == 0 && s.pm1a_event == 0x600 && s.pm1_event_length == 4);
    EXPECT(s.gpe0 == 0x620 && s.gpe0_length == 16 && s.smi_cmd == 0xb2 && s.acpi_enable == 2);
    /* The extended address wins where it is a port, and the old one stands where it is memory or zero. */
    make_fadt(fadt, 244);
    fadt[172] = 1;
    put32(fadt, 176, 0xb004);
    fadt[148] = 0;
    put32(fadt, 152, 0xfed00000);
    EXPECT(s5(fadt, 244, q, 13, &s) && s.pm1a_control == 0xb004 && s.pm1a_event == 0x600);
    /* No soft off: a hardware-reduced machine, no control register, one in memory, a table too short. */
    put32(fadt, 112, 1u << 20);
    EXPECT(!s5(fadt, 244, q, 13, &s));
    make_fadt(fadt, 116);
    put32(fadt, 64, 0);
    EXPECT(!s5(fadt, 116, q, 13, &s));
    put32(fadt, 64, 0xfed00000);
    EXPECT(!s5(fadt, 116, q, 13, &s));
    make_fadt(fadt, 116);
    for (size_t n = 0; n < 116; n++)
        EXPECT(!s5(fadt, n, q, 13, &s));

    /* Bytes of any kind after the name: refused or read, within the table. */
    g_rng = SEED;
    for (unsigned r = 0; r < 200000; r++) {
        uint8_t aml[32] = { 0, 0x08, '_', 'S', '5', '_', 0x12 };
        for (size_t i = 7; i < sizeof(aml); i++)
            aml[i] = (uint8_t)(next() & 3 ? next() & 0x0f : next());
        if (s5(fadt, 116, aml, 8 + next() % 25, &s))
            EXPECT(s.type_a < 8 && s.type_b < 8);
    }
}

static const struct host_test tests[] = {
    { "acpi digest", test_digest },
    { "acpi q35 madt", test_q35 },
    { "acpi soft off", test_soft_off },
};

int main(void)
{
    if (getenv("ACPI_BENCH") != NULL)
        return bench();
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
