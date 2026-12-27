/*
 * test_spec.c - The speculative-execution policy (kernel/arch/<arch>/spec.cee;
 * docs/kernel/security/speculation.md) asked about processors this project's
 * machines are not: QEMU's emulation offers none of the registers and names
 * none of the flaws, so what a real one gets is decided here.
 *
 * What a processor says of itself is written from its maker's documents:
 * Intel's "Affected Processors" and the SDM's CPUID and IA32_ARCH_CAPABILITIES
 * tables, AMD's Processor Programming Reference (CPUID 8000_0008 and
 * 8000_0021), Arm's "Spectre-BHB: Speculative Target Reuse Attacks" and the
 * identification registers of its cores.
 *
 * The x86 file's own reading and writing is under test too: a simulated
 * processor gives its CPUID leaves and refuses, as a real one does with #GP, a
 * register it did not announce or a bit it does not have.
 */

#include "harness.h"

#include <kernel/aarch64_spec_types.h>
#include <kernel/x86_spec_types.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Both files are the arch_* of a kernel of their own; one of them comes in
 * here under other names. */
void aarch64_hardening_report(void);
void aarch64_spec_program(void);
#define arch_hardening_report aarch64_hardening_report
#define arch_spec_program aarch64_spec_program
#include "kernel/arch/aarch64/spec.c"
#undef arch_hardening_report
#undef arch_spec_program

void x86_spec_init(void);
void x86_spec_cpu_start(void);
void x86_spec_run(uint32_t cpu, int32_t pid, uint64_t root);
void x86_spec_guest(uint32_t cpu, uint64_t page);
void x86_spec_after_guest(uint32_t cpu);
void arch_spec_program(void);
void arch_hardening_report(void);

#define BIT(n) (1ull << (n))

/* ---- the log, kept to be read ---- */

static char g_log[4096];

static void keep(int level, const char *line)
{
    (void)level;
    strncat(g_log, line, sizeof(g_log) - strlen(g_log) - 2);
    if (g_log[0] == '\0' || g_log[strlen(g_log) - 1] != '\n')
        strcat(g_log, "\n");
}

/* ---- a simulated x86 processor ---- */

struct x86_sim {
    const char *name;
    const char *vendor;     /* 12 characters */
    uint32_t signature;     /* CPUID.1:EAX */
    uint32_t leaf7_ebx, leaf7_edx, leaf7_2_edx;
    uint32_t ext8_ebx, ext21_eax, ext21_ecx;
    uint64_t arch_caps;
    /* what the policy must come to */
    uint64_t spec_ctrl;
    bool auto_ibrs, ibpb, clear;
    bool flush;             /* the first cache is emptied before a guest runs */
    bool tables;            /* programs get page tables without the kernel */
    const char *open;       /* the line after "open on this processor: " */
};

static const struct x86_sim *g_x86;
static uint64_t g_spec_ctrl, g_efer;
static unsigned g_ibpbs, g_refills, g_flush;
static int g_clear, g_tables, g_starts;

void x86_spec_cpuid(uint32_t leaf, uint32_t subleaf, uint32_t *w)
{
    memset(w, 0, 16);
    if (leaf == 0) {
        w[0] = 7;
        memcpy(&w[1], g_x86->vendor, 4);
        memcpy(&w[3], g_x86->vendor + 4, 4);
        memcpy(&w[2], g_x86->vendor + 8, 4);
    } else if (leaf == 1) {
        w[0] = g_x86->signature;
    } else if (leaf == 7 && subleaf == 0) {
        w[0] = 2;
        w[1] = g_x86->leaf7_ebx;
        w[3] = g_x86->leaf7_edx;
    } else if (leaf == 7 && subleaf == 2) {
        w[3] = g_x86->leaf7_2_edx;
    } else if (leaf == 0x80000000u) {
        w[0] = 0x80000021u;
    } else if (leaf == 0x80000008u) {
        w[1] = g_x86->ext8_ebx;
    } else if (leaf == 0x80000021u) {
        w[0] = g_x86->ext21_eax;
        w[2] = g_x86->ext21_ecx;
    }
}

uint64_t hv_rdmsr(uint32_t msr)
{
    if (msr == 0xC0000080u)
        return g_efer;
    if (msr == 0x10Au && (g_x86->leaf7_edx & BIT(29)))
        return g_x86->arch_caps;
    if (msr == 0x179u)
        return 10;
    fprintf(stderr, "%s: #GP: rdmsr 0x%x\n", g_x86->name, msr);
    abort();
}

void hv_wrmsr(uint32_t msr, uint64_t v)
{
    uint64_t may = 0;
    if (msr == 0xC0000080u) {
        if (!(v & BIT(21)) || (g_x86->ext21_eax & BIT(8))) {
            g_efer = v;
            return;
        }
    } else if (msr == 0x48u) {
        if ((g_x86->leaf7_edx & BIT(26)) || (g_x86->ext8_ebx & BIT(14)))
            may |= BIT(0);
        if ((g_x86->leaf7_edx & BIT(27)) || (g_x86->ext8_ebx & BIT(15)))
            may |= BIT(1);
        if (g_x86->leaf7_2_edx & BIT(2))
            may |= BIT(5) | BIT(6);
        if (g_x86->leaf7_2_edx & BIT(4))
            may |= BIT(10);
        if (may != 0 && (v & ~may) == 0) {
            g_spec_ctrl = v;
            return;
        }
    } else if (msr == 0x49u && v == 1 && ((g_x86->leaf7_edx & BIT(26)) || (g_x86->ext8_ebx & BIT(12)))) {
        g_ibpbs++;
        return;
    }
    fprintf(stderr, "%s: #GP: wrmsr 0x%x 0x%llx\n", g_x86->name, msr, (unsigned long long)v);
    abort();
}

uint64_t x86_spec_read_cr4(void)
{
    return BIT(20) | BIT(21) | BIT(11);
}

void x86_spec_set_clear(bool on)
{
    g_clear = on;
}

void x86_spec_set_flush(bool on)
{
    if (on && !(g_x86->leaf7_edx & BIT(28))) {
        fprintf(stderr, "%s: the first cache cannot be emptied\n", g_x86->name);
        abort();
    }
    g_flush = on;
}

void x86_pti_set(bool on)
{
    g_tables = on;
}

void x86_pti_start(void)
{
    g_starts++;
}

void x86_spec_refill_returns(void)
{
    g_refills++;
}

#define INTEL "GenuineIntel"
#define AMD "AuthenticAMD"
#define IBRS_IBPB BIT(26)
#define STIBP BIT(27)
#define ARCH_CAPS BIT(29)
#define MD_CLEAR BIT(10)
#define SPEC_EDX (IBRS_IBPB | STIBP | MD_CLEAR)

static const struct x86_sim x86_processors[] = {
    { .name = "Core i7-6700 (Skylake), microcode of 2019", .vendor = INTEL, .signature = 0x506E3, .leaf7_ebx = BIT(11),
      .leaf7_edx = SPEC_EDX | BIT(28), .spec_ctrl = 2, .ibpb = true, .clear = true, .flush = true,
      .tables = true, .open = "returns (Retbleed, SRSO), store bypass" },
    { .name = "Core i7-4770 (Haswell) as it was sold", .vendor = INTEL, .signature = 0x306C3, .leaf7_ebx = BIT(11),
      .tables = true, .open = "internal buffers (microcode without MD_CLEAR), "
              "branches between programs (no IBPB), the L1 cache to guests, store bypass" },
    /* RDCL_NO, IBRS_ALL, SKIP_L1DFL_VMENTRY and MDS_NO, but TSX, whose abort reads the same buffers */
    { .name = "Xeon Gold 6230 (Cascade Lake)", .vendor = INTEL, .signature = 0x50657, .leaf7_ebx = BIT(11),
      .leaf7_edx = SPEC_EDX | ARCH_CAPS, .arch_caps = 0x2B, .spec_ctrl = 1, .ibpb = true, .clear = true,
      .open = "store bypass" },
    /* and every _NO since: MDS, TAA, MMIO; RRSBA, with the controls for it and for branch history */
    { .name = "Xeon Platinum 8480+ (Sapphire Rapids)", .vendor = INTEL, .signature = 0x806F8, .leaf7_ebx = BIT(11),
      .leaf7_edx = SPEC_EDX | ARCH_CAPS, .leaf7_2_edx = 0x1F,
      .arch_caps = BIT(0) | BIT(1) | BIT(3) | BIT(5) | BIT(8) | (7 * BIT(13)) | BIT(17) | BIT(19),
      .spec_ctrl = 1 | BIT(6) | BIT(10), .ibpb = true, .open = "store bypass" },
    { .name = "the same without its history controls", .vendor = INTEL, .signature = 0x806F8,
      .leaf7_edx = SPEC_EDX | ARCH_CAPS,
      .arch_caps = BIT(0) | BIT(1) | BIT(3) | BIT(5) | BIT(8) | (7 * BIT(13)) | BIT(17) | BIT(19),
      .spec_ctrl = 1, .ibpb = true, .open = "branch history, store bypass" },
    { .name = "Processor N100 (Gracemont): its register file reads out", .vendor = INTEL, .signature = 0xB06E0,
      .leaf7_edx = SPEC_EDX | ARCH_CAPS, .leaf7_2_edx = 0x1F,
      .arch_caps = BIT(0) | BIT(1) | BIT(3) | BIT(4) | BIT(5) | BIT(8) | (7 * BIT(13)) | BIT(28),
      .spec_ctrl = 1 | BIT(10), .ibpb = true, .clear = true, .open = "nothing this kernel knows of" },
    { .name = "Atom N270 (Bonnell): in order", .vendor = INTEL, .signature = 0x106C2,
      .open = "nothing this kernel knows of" },
    { .name = "Ryzen 7 3700X (Zen 2)", .vendor = AMD, .signature = 0x870F10, .ext8_ebx = BIT(12) | BIT(15) | BIT(14),
      .spec_ctrl = 2, .ibpb = true, .open = "returns (Retbleed, SRSO), store bypass" },
    /* automatic IBRS; and AMD's own leak of the store queue and the L1 cache, with a VERW that clears them */
    { .name = "Ryzen 9 7950X (Zen 4), microcode of 2025", .vendor = AMD, .signature = 0xA60F12,
      .ext8_ebx = BIT(12) | BIT(14) | BIT(15), .ext21_eax = BIT(5) | BIT(8), .spec_ctrl = 2, .auto_ibrs = true,
      .ibpb = true, .clear = true, .open = "returns (Retbleed, SRSO), store bypass" },
    { .name = "Ryzen 9 9950X (Zen 5)", .vendor = AMD, .signature = 0xB40F40, .ext8_ebx = BIT(12) | BIT(14) | BIT(15),
      .ext21_eax = BIT(5) | BIT(8) | BIT(29), .ext21_ecx = BIT(1) | BIT(2), .spec_ctrl = 2, .auto_ibrs = true,
      .ibpb = true, .open = "store bypass" },
    { .name = "Hygon C86 7185 (Zen)", .vendor = "HygonGenuine", .signature = 0x900F01, .ext8_ebx = BIT(12),
      .ibpb = true, .open = "returns (Retbleed, SRSO), store bypass" },
    { .name = "qemu64 under TCG", .vendor = AMD, .signature = 0xF60FB1,
      .open = "branches between programs (no IBPB), store bypass" },
    /* a maker this file does not know gets the cautious reading */
    { .name = "an unknown maker", .vendor = "CentaurHauls", .signature = 0x006FE,
      .tables = true, .open = "internal buffers (microcode without MD_CLEAR), "
              "branches between programs (no IBPB), the L1 cache to guests, store bypass" },
};

/* The plan itself, for what a debug build does not let through: it clears the
 * buffers on every processor, so that emulated boots take that way out too. */
static struct x86_spec_plan plan_of(const struct x86_sim *s)
{
    uint32_t base = (s->signature >> 8) & 0xF, model = (s->signature >> 4) & 0xF;
    bool amd = strcmp(s->vendor, AMD) == 0 || strcmp(s->vendor, "HygonGenuine") == 0;
    struct x86_spec_cpu c = { .intel = !amd, .amd = amd,
                              .family = base == 0xF ? base + ((s->signature >> 20) & 0xFF) : base,
                              .model = base == 6 || base == 0xF ? model | (((s->signature >> 16) & 0xF) << 4) : model,
                              .leaf7_ebx = s->leaf7_ebx, .leaf7_edx = s->leaf7_edx, .leaf7_2_edx = s->leaf7_2_edx,
                              .ext8_ebx = s->ext8_ebx, .ext21_eax = s->ext21_eax, .ext21_ecx = s->ext21_ecx,
                              .arch_caps = s->arch_caps };
    struct x86_spec_plan p;
    x86_spec_decide(&c, &p);
    return p;
}

static void every_x86_processor_gets_what_it_offers_and_no_more(void)
{
    for (size_t i = 0; i < sizeof(x86_processors) / sizeof(x86_processors[0]); i++) {
        const struct x86_sim *p = g_x86 = &x86_processors[i];
        g_spec_ctrl = 0;
        g_efer = BIT(11);
        g_ibpbs = g_refills = 0;
        g_clear = g_tables = -1;
        g_starts = 0;
        g_log[0] = '\0';
        x86_spec_init();
        x86_spec_cpu_start();
        x86_spec_run(3, 100 + (int)i, 0x7000);   /* another program than the last */
        x86_spec_run(3, 100 + (int)i, 0x7000);   /* the same again, after a kernel thread: nothing to forget */
        arch_hardening_report();
        const char *open = strstr(g_log, "open on this processor: ");
        bool ok = g_spec_ctrl == p->spec_ctrl && !!(g_efer & BIT(21)) == p->auto_ibrs && g_ibpbs == p->ibpb &&
                  g_clear == 1 && g_tables == p->tables && g_starts == 1 &&
                  !!strstr(g_log, "page tables of their own for programs") == p->tables && plan_of(p).clear_buffers == p->clear && g_refills == 1 && open != NULL &&
                  strncmp(open + 24, p->open, strlen(p->open)) == 0 && open[24 + strlen(p->open)] == '\n';
        if (!ok)
            fprintf(stderr, "%s: spec_ctrl 0x%llx efer 0x%llx ibpb %u clear %d\n%s", p->name,
                    (unsigned long long)g_spec_ctrl, (unsigned long long)g_efer, g_ibpbs, g_clear, g_log);
        EXPECT(ok);
    }
}

static void the_guard_boots_line_stands_alone(void)
{
    g_x86 = &x86_processors[0];
    g_log[0] = '\0';
    arch_hardening_report();
    EXPECT(strncmp(g_log, "hardening: x86-64: nx smep smap umip\n", 37) == 0);
    EXPECT(strstr(g_log, "async-error: x86-64: 0 machine-check banks -- every machine check") != NULL);
    EXPECT(strstr(g_log, "hardening: absent") == NULL);
}

/* A guest is nobody's friend: what it teaches a CPU is forgotten before any
 * program or other guest runs there, and what a program did before it. */
static void a_guest_is_kept_apart(void)
{
    for (size_t i = 0; i < sizeof(x86_processors) / sizeof(x86_processors[0]); i++) {
        const struct x86_sim *p = g_x86 = &x86_processors[i];
        const unsigned one = p->ibpb;
        x86_spec_init();
        x86_spec_run(5, 7, 0x9000);
        x86_spec_run(6, 7, 0x9000);
        g_ibpbs = 0;
        x86_spec_guest(5, 0x123000);
        EXPECT(g_ibpbs == one && g_flush == p->flush);
        x86_spec_guest(5, 0x123000);        /* an exit that the kernel answered itself */
        x86_spec_guest(5, 0x123000);
        EXPECT(g_ibpbs == one);
        x86_spec_after_guest(5);               /* back to the program that runs it */
        EXPECT(g_ibpbs == 2 * one);
        x86_spec_after_guest(5);               /* a call that ran no guest */
        x86_spec_run(5, 7, 0x9000);
        EXPECT(g_ibpbs == 2 * one);
        x86_spec_guest(5, 0x123000);
        x86_spec_guest(5, 0x456000);        /* another guest */
        EXPECT(g_ibpbs == 4 * one);
        x86_spec_run(5, 8, 0xA000);         /* another program, while the guest's waits */
        x86_spec_run(5, 7, 0x9000);
        EXPECT(g_ibpbs == 6 * one);
        x86_spec_guest(5, 0x456000);
        x86_spec_run(5, 7, 0x9000);         /* the same program's other thread */
        EXPECT(g_ibpbs == 8 * one);
        x86_spec_after_guest(5);
        x86_spec_run(6, 7, 0x9000);         /* on another CPU */
        x86_spec_guest(6, 0x456000);
        x86_spec_after_guest(6);
        EXPECT(g_ibpbs == 10 * one);
    }
}

/* Whatever a processor or a hypervisor announces, in any combination, no
 * register or bit is touched that was not announced (hv_wrmsr aborts), and
 * nothing that could be done is left undone without being named. */
static void no_combination_of_announcements_faults_or_hides(void)
{
    uint64_t x = 0x9E3779B97F4A7C15ull;
    for (unsigned n = 0; n < 200000; n++) {
        struct x86_sim s = { .name = "a random one", .vendor = (n & 1) ? INTEL : AMD };
        uint64_t r[8];
        for (int i = 0; i < 8; i++) {
            x ^= x << 13, x ^= x >> 7, x ^= x << 17;
            r[i] = x;
        }
        s.signature = (uint32_t)r[0] & 0x0FFF0FFFu;
        s.leaf7_ebx = (uint32_t)r[1];
        s.leaf7_edx = (uint32_t)r[2];
        s.leaf7_2_edx = (uint32_t)r[3];
        s.ext8_ebx = (uint32_t)r[4];
        s.ext21_eax = (uint32_t)r[5];
        s.ext21_ecx = (uint32_t)r[6];
        s.arch_caps = r[7];
        g_x86 = &s;
        g_ibpbs = 0;
        x86_spec_init();
        x86_spec_cpu_start();
        x86_spec_run(n % 64, (int)n, x & 0xFFFFFFF000);
        x86_spec_guest(n % 64, x & 0xFFFFFFF000);
        x86_spec_after_guest(n % 64);

        struct x86_spec_plan p = plan_of(&s);
        EXPECT(!(p.ibpb && p.open_programs));
        EXPECT(!(p.clear_buffers && p.open_buffers));
        bool atom = (s.signature & 0xF00) < 0x600;      /* before the Pentium Pro */
        uint32_t m = ((s.signature >> 4) & 0xF) | ((s.signature >> 12) & 0xF0);
        if ((s.signature & 0xF00) == 0x600)
            atom = m == 0x1C || m == 0x26 || m == 0x27 || m == 0x35 || m == 0x36;
        if ((n & 1) && !atom) {
            EXPECT(p.own_tables == !(s.arch_caps & 1));
            EXPECT((s.arch_caps & (BIT(0) | BIT(3))) != 0 || p.flush_l1 != p.open_guests);
            EXPECT((s.arch_caps & BIT(5)) || p.clear_buffers || p.open_buffers);
        }
    }
}

/* ---- AArch64 ---- */

#define CSV2(n) ((uint64_t)(n) << 56)
#define CSV3 BIT(60)
#define ENTRY_CLRBHB 0x80000000u
#define ENTRY_HVC 0x40000000u
#define ENTRY_SMC 0x60000000u

static const struct {
    const char *name;
    struct aarch64_spec_cpu cpu;
    bool smc;
    struct aarch64_spec_plan want;
} arm_processors[] = {
    { "Cortex-A53 r0p4", { .midr = 0x410FD034, .pfr0 = 0x2222 }, false, { 0 } },
    { "Cortex-A55 r2p0", { .midr = 0x412FD050, .pfr0 = CSV2(1) }, false, { 0 } },
    { "Cortex-A72 r0p3 (QEMU's, the Raspberry Pi 4's) without firmware help", { .midr = 0x410FD083, .pfr0 = 0x2222 },
      false, { .entry = 8, .open_programs = true, .open_store = true } },
    { "the same with Trusted Firmware", { .midr = 0x410FD083, .pfr0 = 0x2222, .firmware_targets = true,
                                         .firmware_history = true },
      true, { .entry = 8, .call_firmware = true, .open_store = true } },
    { "Cortex-A75 with Trusted Firmware", { .midr = 0x413FD0A1, .pfr0 = 0, .firmware_targets = true,
                                           .firmware_history = true },
      true, { .entry = ENTRY_SMC, .call_firmware = true, .open_meltdown = true, .open_store = true } },
    { "Cortex-A73 as a guest whose host offers the calls", { .midr = 0x410FD092, .firmware_targets = true,
                                                             .firmware_history = true },
      false, { .entry = ENTRY_HVC, .call_firmware = true, .open_store = true } },
    { "Neoverse-N1 r3p1 (Graviton 2, Ampere Altra)", { .midr = 0x413FD0C1, .pfr0 = CSV2(1) | CSV3 }, true,
      { .entry = 24, .open_store = true } },
    { "Cortex-A76 r4p1 (Raspberry Pi 5)", { .midr = 0x414FD0B1, .pfr0 = CSV2(1) | CSV3 }, true,
      { .entry = 24, .open_store = true } },
    { "Neoverse-V1 r1p1 (Graviton 3)", { .midr = 0x411FD401, .pfr0 = CSV2(1) | CSV3 }, true,
      { .entry = 32, .open_store = true } },
    { "Neoverse-V2 r0p1 (Graviton 4, Grace)", { .midr = 0x410FD4F1, .pfr0 = CSV2(1) | CSV3 }, true,
      { .entry = 132, .open_store = true } },
    { "a core with FEAT_CLRBHB", { .midr = 0x410FD8E0, .pfr0 = CSV2(2) | CSV3, .isar2 = BIT(28) }, true,
      { .entry = ENTRY_CLRBHB, .open_store = true } },
    { "a core with FEAT_ECBHB", { .midr = 0x410FD8E0, .pfr0 = CSV2(2) | CSV3, .mmfr1 = BIT(60) }, true,
      { .open_store = true } },
    { "QEMU's max: FEAT_CSV2_3", { .midr = 0x000F0510, .pfr0 = CSV2(3) | CSV3 }, false, { .open_store = true } },
    { "another maker's core that says nothing", { .midr = 0x610F0230, .pfr0 = CSV2(1) | CSV3 }, false,
      { .open_history = true, .open_store = true } },
};

static void every_arm_core_gets_what_it_needs(void)
{
    for (size_t i = 0; i < sizeof(arm_processors) / sizeof(arm_processors[0]); i++) {
        struct aarch64_spec_plan p;
        memset(&p, 0xA5, sizeof(p));
        aarch64_spec_decide(&arm_processors[i].cpu, arm_processors[i].smc, &p);
        const struct aarch64_spec_plan *w = &arm_processors[i].want;
        bool ok = p.entry == w->entry && p.call_firmware == w->call_firmware && p.open_meltdown == w->open_meltdown &&
                  p.open_history == w->open_history && p.open_programs == w->open_programs &&
                  p.open_store == w->open_store;
        if (!ok)
            fprintf(stderr, "%s: entry 0x%x firmware %d open %d %d %d %d\n", arm_processors[i].name, p.entry,
                    p.call_firmware, p.open_meltdown, p.open_history, p.open_programs, p.open_store);
        EXPECT(ok);
    }
}

uint64_t aarch64_spec_read_sctlr(void)
{
    return 0;
}

/* A machine with two kinds of core, and its firmware. */
static uint64_t g_ids[4];
static uint32_t g_entry;
static int g_version_known, g_calls[2];

void aarch64_spec_read_ids(uint64_t *ids)
{
    memcpy(ids, g_ids, sizeof(g_ids));
}

void aarch64_spec_set_entry(uint32_t how)
{
    g_entry = how;
}

int64_t aarch64_smccc(bool hvc, uint32_t function, uint64_t argument)
{
    EXPECT(!hvc);
    if (function == 0x8400000Au)            /* PSCI_FEATURES(SMCCC_VERSION) */
        return argument == 0x80000000u && g_version_known ? 0 : -1;
    EXPECT(g_version_known);                 /* older firmware does not know what follows */
    if (function == 0x80000000u)
        return 0x10002;
    if (function == 0x80000001u)
        return argument == 0x80008000u ? 0 : argument == 0x80003FFFu ? 1 : -1;
    if (function == 0x80008000u)
        return g_calls[0]++, 0;
    return -1;
}

static void a_machine_that_mixes_cores_serves_the_neediest(void)
{
    g_version_known = 1;
    g_log[0] = '\0';
    g_ids[0] = 0x410FD034;                  /* boots on a Cortex-A53, which needs nothing */
    g_ids[1] = 0x2222;
    aarch64_spec_init(0);
    EXPECT(g_entry == 0);
    aarch64_spec_run(0, 1, 0x1000);
    EXPECT(g_calls[0] == 0);
    EXPECT(strstr(g_log, "open on this processor: nothing this kernel knows of") != NULL);
    g_ids[0] = 0x410FD083;                  /* then a Cortex-A72 starts */
    aarch64_spec_cpu_start();
    EXPECT(g_entry == 8);
    aarch64_spec_run(0, 1, 0x1000);         /* the same program: its own history is its own */
    EXPECT(g_calls[0] == 0);
    aarch64_spec_run(0, 2, 0x2000);
    EXPECT(g_calls[0] == 1);
    aarch64_spec_run(0, 2, 0x3000);         /* exec: the pid stays, the program does not */
    EXPECT(g_calls[0] == 2);
    aarch64_spec_run(0, 3, 0x3000);         /* a new process whose tables stand where the old one's did */
    EXPECT(g_calls[0] == 3);
    aarch64_spec_run(1, 3, 0x3000);         /* on another CPU, which last ran something else */
    EXPECT(g_calls[0] == 4);
    aarch64_spec_guest(1, 0x7000);          /* a guest */
    aarch64_spec_guest(1, 0x7000);
    EXPECT(g_calls[0] == 5);
    aarch64_spec_after_guest(1);
    aarch64_spec_after_guest(1);
    EXPECT(g_calls[0] == 6);
    aarch64_spec_run(1, 3, 0x3000);
    EXPECT(g_calls[0] == 6);
    g_ids[0] = 0x410FD034;                  /* and another A53 does not take it back */
    aarch64_spec_cpu_start();
    EXPECT(g_entry == 8);
}

static void firmware_that_does_not_know_the_calls_is_not_given_them(void)
{
    g_version_known = 0;
    g_calls[0] = 0;
    g_log[0] = '\0';
    g_ids[0] = 0x410FD083;
    aarch64_spec_init(0);                   /* aarch64_smccc checks */
    EXPECT(strstr(g_log, "8 branches at each entry") != NULL);
    aarch64_spec_init(-1);                  /* no firmware at all */
}

static const struct host_test tests[] = {
    { "spec every x86 processor gets what it offers and no more", every_x86_processor_gets_what_it_offers_and_no_more },
    { "spec the guard boots line stands alone", the_guard_boots_line_stands_alone },
    { "spec a guest is kept apart", a_guest_is_kept_apart },
    { "spec no combination of announcements faults or hides", no_combination_of_announcements_faults_or_hides },
    { "spec every arm core gets what it needs", every_arm_core_gets_what_it_needs },
    { "spec a machine that mixes cores serves the neediest", a_machine_that_mixes_cores_serves_the_neediest },
    { "spec firmware that does not know the calls is not given them", firmware_that_does_not_know_the_calls_is_not_given_them },
};

int main(void)
{
    harness_klog_hook = keep;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
