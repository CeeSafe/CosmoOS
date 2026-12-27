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
#include <kernel/errno.h>
#include <kernel/percpu.h>
#include <kernel/thread.h>
#include <kernel/x86_spec_types.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Both files are the arch_* of a kernel of their own; one of them comes in
 * here under other names. */
void aarch64_hardening_report(void);
void aarch64_spec_program(void);
uint32_t aarch64_spec_has(void);
void aarch64_spec_wish(uint8_t wishes, void *frame);
#define arch_hardening_report aarch64_hardening_report
#define arch_spec_program aarch64_spec_program
#define arch_spec_has aarch64_spec_has
#define arch_spec_wish aarch64_spec_wish
#include "kernel/arch/aarch64/spec.c"
#undef arch_hardening_report
#undef arch_spec_program
#undef arch_spec_has
#undef arch_spec_wish

/* kernel/process/spec_control.cee, over the x86 one. */
int64_t spec_control_state(uint8_t wishes, uint32_t has, uint64_t which);
int64_t spec_control_asked(uint8_t wishes, uint32_t has, uint64_t which, uint64_t value);
int64_t spec_control_get(uint64_t which);
int64_t spec_control_set(uint64_t which, uint64_t value, void *frame);
void spec_control_exec(struct thread *t);
size_t spec_control_lines(uint8_t wishes, uint8_t *out);

void x86_spec_init(void);
void x86_spec_cpu_start(void);
void x86_spec_run(uint32_t cpu, int32_t pid, uint64_t root);
void x86_spec_guest(uint32_t cpu, uint64_t page);
void x86_spec_after_guest(uint32_t cpu);
void x86_spec_thread(uint32_t cpu, uint8_t wishes);
uint32_t arch_spec_has(void);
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
    int store;              /* how a thread has store bypass off: 1 IA32_SPEC_CTRL, 2 VIRT_SPEC_CTRL, 0 not at all */
};

static const struct x86_sim *g_x86;
static uint64_t g_spec_ctrl, g_virt_ctrl, g_efer;
static unsigned g_ctrl_writes;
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
        if ((g_x86->leaf7_edx & BIT(31)) || (g_x86->ext8_ebx & BIT(24)))
            may |= BIT(2);
        if (g_x86->leaf7_2_edx & BIT(2))
            may |= BIT(5) | BIT(6);
        if (g_x86->leaf7_2_edx & BIT(4))
            may |= BIT(10);
        if (may != 0 && (v & ~may) == 0) {
            g_spec_ctrl = v;
            g_ctrl_writes++;
            return;
        }
    } else if (msr == 0xC001011Fu && (g_x86->ext8_ebx & BIT(25)) && (v & ~BIT(2)) == 0) {
        g_virt_ctrl = v;
        g_ctrl_writes++;
        return;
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
#define SSBD BIT(31)
#define SPEC_EDX (IBRS_IBPB | STIBP | MD_CLEAR)
#define ASKS "store bypass in programs that do not ask"

static const struct x86_sim x86_processors[] = {
    { .name = "Core i7-6700 (Skylake), microcode of 2019", .vendor = INTEL, .signature = 0x506E3, .leaf7_ebx = BIT(11),
      .leaf7_edx = SPEC_EDX | SSBD | BIT(28), .spec_ctrl = 2, .ibpb = true, .clear = true, .flush = true,
      .tables = true, .store = 1, .open = "returns (Retbleed, SRSO), " ASKS },
    { .name = "Core i7-4770 (Haswell) as it was sold", .vendor = INTEL, .signature = 0x306C3, .leaf7_ebx = BIT(11),
      .tables = true, .open = "internal buffers (microcode without MD_CLEAR), "
              "branches between programs (no IBPB), the L1 cache to guests, store bypass" },
    /* RDCL_NO, IBRS_ALL, SKIP_L1DFL_VMENTRY and MDS_NO, but TSX, whose abort reads the same buffers */
    { .name = "Xeon Gold 6230 (Cascade Lake)", .vendor = INTEL, .signature = 0x50657, .leaf7_ebx = BIT(11),
      .leaf7_edx = SPEC_EDX | SSBD | ARCH_CAPS, .arch_caps = 0x2B, .spec_ctrl = 1, .ibpb = true, .clear = true,
      .store = 1, .open = ASKS },
    /* and every _NO since: MDS, TAA, MMIO; RRSBA, with the controls for it and for branch history */
    { .name = "Xeon Platinum 8480+ (Sapphire Rapids)", .vendor = INTEL, .signature = 0x806F8, .leaf7_ebx = BIT(11),
      .leaf7_edx = SPEC_EDX | SSBD | ARCH_CAPS, .leaf7_2_edx = 0x1F,
      .arch_caps = BIT(0) | BIT(1) | BIT(3) | BIT(5) | BIT(8) | (7 * BIT(13)) | BIT(17) | BIT(19),
      .spec_ctrl = 1 | BIT(6) | BIT(10), .ibpb = true, .store = 1, .open = ASKS },
    { .name = "the same without its history controls", .vendor = INTEL, .signature = 0x806F8,
      .leaf7_edx = SPEC_EDX | ARCH_CAPS,
      .arch_caps = BIT(0) | BIT(1) | BIT(3) | BIT(5) | BIT(8) | (7 * BIT(13)) | BIT(17) | BIT(19),
      .spec_ctrl = 1, .ibpb = true, .open = "branch history, store bypass" },
    { .name = "Processor N100 (Gracemont): its register file reads out", .vendor = INTEL, .signature = 0xB06E0,
      .leaf7_edx = SPEC_EDX | SSBD | ARCH_CAPS, .leaf7_2_edx = 0x1F,
      .arch_caps = BIT(0) | BIT(1) | BIT(3) | BIT(4) | BIT(5) | BIT(8) | (7 * BIT(13)) | BIT(28),
      .spec_ctrl = 1 | BIT(10), .ibpb = true, .clear = true, .open = "nothing this kernel knows of" },
    { .name = "Atom N270 (Bonnell): in order", .vendor = INTEL, .signature = 0x106C2,
      .open = "nothing this kernel knows of" },
    { .name = "Ryzen 7 3700X (Zen 2)", .vendor = AMD, .signature = 0x870F10, .ext8_ebx = BIT(12) | BIT(15) | BIT(14) | BIT(24),
      .spec_ctrl = 2, .ibpb = true, .store = 1, .open = "returns (Retbleed, SRSO), " ASKS },
    /* automatic IBRS; and AMD's own leak of the store queue and the L1 cache, with a VERW that clears them */
    { .name = "Ryzen 9 7950X (Zen 4), microcode of 2025", .vendor = AMD, .signature = 0xA60F12,
      .ext8_ebx = BIT(12) | BIT(14) | BIT(15) | BIT(24), .ext21_eax = BIT(5) | BIT(8), .spec_ctrl = 2, .auto_ibrs = true,
      .ibpb = true, .clear = true, .store = 1, .open = "returns (Retbleed, SRSO), " ASKS },
    { .name = "Ryzen 9 9950X (Zen 5)", .vendor = AMD, .signature = 0xB40F40,
      .ext8_ebx = BIT(12) | BIT(14) | BIT(15) | BIT(24),
      .ext21_eax = BIT(5) | BIT(8) | BIT(29), .ext21_ecx = BIT(1) | BIT(2), .spec_ctrl = 2, .auto_ibrs = true,
      .ibpb = true, .store = 1, .open = ASKS },
    { .name = "Hygon C86 7185 (Zen)", .vendor = "HygonGenuine", .signature = 0x900F01, .ext8_ebx = BIT(12),
      .ibpb = true, .open = "returns (Retbleed, SRSO), store bypass" },
    { .name = "Ryzen 7 1700 (Zen) as a guest: a register for the store bypass alone", .vendor = AMD, .signature = 0x800F11,
      .ext8_ebx = BIT(12) | BIT(14) | BIT(15) | BIT(25), .spec_ctrl = 2, .ibpb = true, .store = 2,
      .open = "returns (Retbleed, SRSO), " ASKS },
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
        g_spec_ctrl = g_virt_ctrl = 0;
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

static struct thread g_me;
static struct percpu g_cpu = { .current = &g_me };

struct percpu *arch_percpu_get(void)
{
    return &g_cpu;
}

enum { ENABLE = 2, DISABLE = 4, FORCE = 8, NOEXEC = 16 };      /* PR_SPEC_*, with 1 where it can be changed */

/* A thread that asks has it from its next instruction, on whichever CPU it runs, and no other thread does. */
static void a_thread_has_what_it_asked_for_and_no_other(void)
{
    for (size_t i = 0; i < sizeof(x86_processors) / sizeof(x86_processors[0]); i++) {
        const struct x86_sim *p = g_x86 = &x86_processors[i];
        const uint64_t base = p->spec_ctrl;
        const bool stibp = base & BIT(1), leaks = strstr(p->open, "store bypass") != NULL;
        g_spec_ctrl = g_virt_ctrl = 0;
        x86_spec_init();
        x86_spec_cpu_start();
        g_ctrl_writes = 0;
        g_me.spec = 0;
        x86_spec_thread(0, 0);
        EXPECT(g_ctrl_writes == 0 && g_spec_ctrl == base);

        int64_t store = spec_control_get(0), targets = spec_control_get(1);
        EXPECT(store == (!leaks ? 0 : p->store ? 1 + ENABLE : ENABLE));
        EXPECT(targets == (stibp ? 1 + DISABLE : p->ibpb || p->auto_ibrs || base ? DISABLE : ENABLE));
        EXPECT(spec_control_get(2) == FORCE && spec_control_get(3) == -ENODEV && spec_control_get(1ull << 32) == -ENODEV);
        EXPECT(spec_control_set(2, ENABLE, NULL) == -EPERM && spec_control_set(3, ENABLE, NULL) == -ENODEV);
        EXPECT(g_ctrl_writes == 0 && g_me.spec == 0);

        const uint64_t on = p->store == 1 ? BIT(2) : 0, virt = p->store == 2 ? BIT(2) : 0;
        EXPECT(spec_control_set(0, DISABLE, NULL) == (p->store ? 0 : -ENXIO));
        EXPECT(g_spec_ctrl == (base | on) && g_virt_ctrl == virt && g_ctrl_writes == (p->store ? 1 : 0));
        uint8_t mine = g_me.spec;
        x86_spec_thread(0, mine);               /* another of its threads, or the same again: nothing written */
        EXPECT(g_ctrl_writes == (p->store ? 1 : 0));
        x86_spec_thread(0, 0);                  /* a program that asked for nothing */
        EXPECT(g_spec_ctrl == base && g_virt_ctrl == 0);
        x86_spec_thread(0, mine);
        EXPECT(g_spec_ctrl == (base | on) && g_virt_ctrl == virt);

        EXPECT(spec_control_set(1, ENABLE, NULL) == (stibp || targets == ENABLE ? 0 : -EPERM));
        EXPECT(g_spec_ctrl == ((stibp ? base & ~BIT(1) : base) | on) && g_virt_ctrl == virt);
        x86_spec_thread(0, 0);
        EXPECT(g_spec_ctrl == base && g_virt_ctrl == 0);
        EXPECT(spec_control_set(1, FORCE, NULL) == (targets == ENABLE ? -EPERM : 0));
        EXPECT(spec_control_set(1, ENABLE, NULL) == (targets == ENABLE ? 0 : -EPERM));
        EXPECT(g_spec_ctrl == (base | on));

        g_me.spec = 0;                          /* until exec */
        x86_spec_thread(0, 0);
        if (p->store) {
            EXPECT(spec_control_set(0, NOEXEC, NULL) == 0 && spec_control_get(0) == 1 + NOEXEC);
            EXPECT((g_spec_ctrl | g_virt_ctrl) & BIT(2));
            spec_control_exec(&g_me);
            EXPECT(spec_control_get(0) == 1 + ENABLE && g_spec_ctrl == base && g_virt_ctrl == 0);
            EXPECT(spec_control_set(0, FORCE, NULL) == 0);
            spec_control_exec(&g_me);
            EXPECT(spec_control_get(0) == 1 + FORCE && ((g_spec_ctrl | g_virt_ctrl) & BIT(2)));
        }
        g_me.spec = 0;
        x86_spec_thread(0, 0);
    }
}

/* prctl's rules, written out once more: every wish a thread can have, on every kind of machine, asked everything. */
static void the_rules_hold_for_every_wish(void)
{
    static const uint64_t values[] = { 0, 1, 2, 3, 4, 5, 6, 8, 12, 16, 17, 32, 0x100000002ull, ~0ull };
    unsigned states = 0;
    for (uint32_t has = 0; has < 64; has++) {
        bool safe = has & SPEC_STORE_SAFE, sw = has & SPEC_STORE_SWITCH, kept = has & SPEC_STORE_KEPT;
        bool any = has & SPEC_HAS_TARGETS, tkept = has & SPEC_TARGETS_KEPT, tsw = has & SPEC_TARGETS_SWITCH;
        if ((safe && (sw || kept)) || (!any && (tkept || tsw)) || (tsw && !tkept))
            continue;                           /* no machine says these */
        uint8_t reached[64] = { 0 }, todo[64];
        unsigned n = 1;
        todo[0] = 0;
        reached[0] = 1;
        while (n > 0) {
            uint8_t w = todo[--n];
            states++;
            for (uint64_t which = 0; which < 3; which++) {
                int64_t now = spec_control_state(w, has, which);
                EXPECT(now == -ENODEV || now == 0 || now == 2 || now == 4 || now == 8 || now == 3 || now == 5 || now == 9 ||
                       now == 17);
                EXPECT((now == -ENODEV) == (which > 0 && !any));
                EXPECT(which != 0 || !(now & 1) || sw);
                EXPECT(which != 1 || now < 0 || !!(now & 1) == tsw);
                for (size_t v = 0; v < sizeof(values) / sizeof(values[0]); v++) {
                    uint64_t to = values[v];
                    int64_t rc = spec_control_asked(w, has, which, to);
                    int64_t then = rc < 0 ? 0 : spec_control_state((uint8_t)rc, has, which);
                    bool known = to == ENABLE || to == DISABLE || to == FORCE || (to == NOEXEC && which == 0);
                    int64_t want = now < 0 ? -ENODEV : which == 2 ? -EPERM : which == 0 && !sw ? -ENXIO : !known ? -ERANGE :
                                   now == 1 + FORCE && (to == ENABLE || to == NOEXEC) ? -EPERM :
                                   which == 1 && !tsw && (to == ENABLE) != (now == ENABLE) ? -EPERM : 0;
                    EXPECT((rc < 0 ? rc : 0) == want);
                    if (rc < 0)
                        continue;
                    EXPECT(rc < 64);
                    if (now & 1)                /* it is as was asked, and a forced one stays forced */
                        EXPECT(then == 1 + (now == 1 + FORCE ? FORCE : (int64_t)to));
                    EXPECT(spec_control_state((uint8_t)rc, has, 1 - which) == spec_control_state(w, has, 1 - which));
                    if (!reached[rc & 63])
                        reached[rc & 63] = 1, todo[n++] = (uint8_t)rc;
                }
            }
        }
    }
    EXPECT(states == 13 * 6);                   /* 13 kinds of machine and wish for the first, 6 for the second */
}

static void proc_status_says_it_in_linuxs_words(void)
{
    static const struct {
        const char *name;
        uint8_t wishes;
        const char *text;
    } cases[] = {
        { "Core i7-6700", 0, "Speculation_Store_Bypass:\tthread vulnerable\nSpeculationIndirectBranch:\tconditional disabled\n" },
        { "Core i7-6700", SPEC_STORE_OFF | SPEC_TARGETS_ON,
          "Speculation_Store_Bypass:\tthread mitigated\nSpeculationIndirectBranch:\tconditional enabled\n" },
        { "Core i7-6700", SPEC_STORE_OFF | SPEC_STORE_NOEXEC | SPEC_TARGETS_HELD,
          "Speculation_Store_Bypass:\tthread mitigated\nSpeculationIndirectBranch:\tconditional force disabled\n" },
        { "Core i7-6700", SPEC_STORE_OFF | SPEC_STORE_HELD,
          "Speculation_Store_Bypass:\tthread force mitigated\nSpeculationIndirectBranch:\tconditional disabled\n" },
        { "Core i7-6700", SPEC_STORE_OFF | SPEC_STORE_HELD | SPEC_TARGETS_HELD,     /* the longest */
          "Speculation_Store_Bypass:\tthread force mitigated\nSpeculationIndirectBranch:\tconditional force disabled\n" },
        { "Processor N100", 0, "Speculation_Store_Bypass:\tnot vulnerable\nSpeculationIndirectBranch:\talways disabled\n" },
        { "qemu64", 0, "Speculation_Store_Bypass:\tvulnerable\nSpeculationIndirectBranch:\talways enabled\n" },
    };
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        for (size_t i = 0; i < sizeof(x86_processors) / sizeof(x86_processors[0]); i++)
            if (strncmp(x86_processors[i].name, cases[c].name, strlen(cases[c].name)) == 0)
                g_x86 = &x86_processors[i];
        x86_spec_init();
        uint8_t out[160];
        memset(out, '#', sizeof(out));
        size_t n = spec_control_lines(cases[c].wishes, out);
        EXPECT(n == strlen(cases[c].text) && n < 128 && memcmp(out, cases[c].text, n) == 0 && out[128] == '#');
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
        x86_spec_thread(n % 64, (uint8_t)(x & 63));
        x86_spec_guest(n % 64, x & 0xFFFFFFF000);
        x86_spec_after_guest(n % 64);
        x86_spec_thread(n % 64, 0);

        struct x86_spec_plan p = plan_of(&s);
        EXPECT(!(p.ibpb && p.open_programs));
        EXPECT(!(p.clear_buffers && p.open_buffers));
        EXPECT(p.store_switch == 0 || p.open_store);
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
#define SSBS(n) ((uint64_t)(n) << 4)
#define NO_WORD .firmware_store = -1     /* firmware that does not know SMCCC_ARCH_WORKAROUND_2 */
#define ENTRY_CLRBHB 0x80000000u
#define ENTRY_HVC 0x40000000u
#define ENTRY_SMC 0x60000000u

static const struct {
    const char *name;
    struct aarch64_spec_cpu cpu;
    bool smc;
    struct aarch64_spec_plan want;
} arm_processors[] = {
    { "Cortex-A53 r0p4", { .midr = 0x410FD034, .pfr0 = 0x2222, NO_WORD }, false, { 0 } },
    { "Cortex-A55 r2p0", { .midr = 0x412FD050, .pfr0 = CSV2(1), .pfr1 = SSBS(1), NO_WORD }, false, { .store_bit = true } },
    { "Cortex-A72 r0p3 (QEMU's, the Raspberry Pi 4's) without firmware help", { .midr = 0x410FD083, .pfr0 = 0x2222, NO_WORD },
      false, { .entry = 8, .open_programs = true, .store_leaks = true, .open_store = true } },
    { "the same with Trusted Firmware", { .midr = 0x410FD083, .pfr0 = 0x2222, .firmware_targets = true,
                                         .firmware_history = true, .firmware_store = 0 },
      true, { .entry = 8, .call_firmware = true, .store_leaks = true } },
    { "Cortex-A75 with Trusted Firmware", { .midr = 0x413FD0A1, .pfr0 = 0, .firmware_targets = true,
                                           .firmware_history = true, .firmware_store = 0 },
      true, { .entry = ENTRY_SMC, .call_firmware = true, .open_meltdown = true, .store_leaks = true } },
    { "Cortex-A73 as a guest whose host offers the calls", { .midr = 0x410FD092, .firmware_targets = true,
                                                             .firmware_history = true, .firmware_store = 1 },
      false, { .entry = ENTRY_HVC, .call_firmware = true } },
    { "Neoverse-N1 r3p1 (Graviton 2, Ampere Altra)", { .midr = 0x413FD0C1, .pfr0 = CSV2(1) | CSV3, .pfr1 = SSBS(2), NO_WORD }, true,
      { .entry = 24, .store_leaks = true, .store_bit = true } },
    { "Cortex-A76 r4p1 (Raspberry Pi 5)", { .midr = 0x414FD0B1, .pfr0 = CSV2(1) | CSV3, .pfr1 = SSBS(1), NO_WORD }, true,
      { .entry = 24, .store_leaks = true, .store_bit = true } },
    { "Neoverse-V1 r1p1 (Graviton 3)", { .midr = 0x411FD401, .pfr0 = CSV2(1) | CSV3 | BIT(48), .pfr1 = SSBS(2), NO_WORD }, true,
      { .timing_bit = true, .entry = 32, .store_leaks = true, .store_bit = true } },
    { "Neoverse-V2 r0p1 (Graviton 4, Grace)", { .midr = 0x410FD4F1, .pfr0 = CSV2(1) | CSV3, .pfr1 = SSBS(2), NO_WORD }, true,
      { .entry = 132, .store_leaks = true, .store_bit = true } },
    { "a core with FEAT_CLRBHB", { .midr = 0x410FD8E0, .pfr0 = CSV2(2) | CSV3, .isar2 = BIT(28), NO_WORD }, true,
      { .entry = ENTRY_CLRBHB, .store_leaks = true, .open_store = true } },
    { "a core with FEAT_ECBHB", { .midr = 0x410FD8E0, .pfr0 = CSV2(2) | CSV3, .mmfr1 = BIT(60), .firmware_store = -2 }, true,
      { .entry = 0 } },
    { "QEMU's max: FEAT_CSV2_3", { .midr = 0x000F0510, .pfr0 = CSV2(3) | CSV3, .pfr1 = SSBS(2), NO_WORD }, false, { .store_leaks = true, .store_bit = true } },
    { "another maker's core that says nothing", { .midr = 0x610F0230, .pfr0 = CSV2(1) | CSV3, NO_WORD }, false,
      { .open_history = true, .store_leaks = true, .open_store = true } },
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
                  p.open_store == w->open_store && p.store_leaks == w->store_leaks && p.store_bit == w->store_bit &&
                  p.timing_bit == w->timing_bit;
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
static uint64_t g_ids[5];
static uint32_t g_entry;
static int g_version_known, g_calls[2];
static int64_t g_store_word = -1;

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
        return argument == 0x80008000u ? 0 : argument == 0x80003FFFu ? 1 : argument == 0x80007FFFu ? g_store_word : -1;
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

/* PSTATE.SSBS and what a program's registers may carry. In here a boot starts anew only in the plan. */
static void a_program_owns_its_bit_where_every_core_has_it(void)
{
    struct arch_trap_frame f;
    const __typeof__(ceeS_PLAN) fresh = { .store_bit = true, .timing_bit = true };      /* as spec.cee has it */
    g_version_known = 1;
    memset(&f, 0, sizeof(f));

    ceeS_PLAN = fresh;                          /* two kinds of core that have it, and one of them DIT */
    g_log[0] = '\0';
    g_ids[0] = 0x411FD401, g_ids[1] = CSV2(1) | CSV3 | BIT(48), g_ids[4] = SSBS(2);
    aarch64_spec_init(0);
    EXPECT(strstr(g_log, ", store bypass off but for programs that ask\n") != NULL);
    EXPECT(strstr(g_log, "open on this processor: nothing this kernel knows of") != NULL);
    EXPECT(aarch64_spec_user_bits(0) == (BIT(12) | BIT(24)) && aarch64_spec_user_bits(SPEC_STORE_ON) == (BIT(12) | BIT(24)));
    EXPECT(aarch64_spec_user_bits(SPEC_STORE_OFF) == BIT(24) && aarch64_spec_user_bits(SPEC_STORE_OFF | SPEC_STORE_HELD) == BIT(24));
    g_ids[0] = 0x414FD0B1, g_ids[1] = CSV2(1) | CSV3, g_ids[4] = SSBS(1);
    aarch64_spec_cpu_start();
    EXPECT(aarch64_spec_user_bits(0) == BIT(12) && aarch64_spec_user_bits(SPEC_STORE_OFF | SPEC_STORE_NOEXEC) == 0);
    EXPECT(aarch64_spec_has() == (SPEC_STORE_SWITCH | SPEC_STORE_KEPT));
    EXPECT(spec_control_state(0, aarch64_spec_has(), 0) == 1 + DISABLE);
    EXPECT(spec_control_state(0, aarch64_spec_has(), 1) == -ENODEV);
    EXPECT(aarch64_spec_start_bits(0) == 0 && aarch64_spec_start_bits(SPEC_STORE_OFF) == 0);
    EXPECT(aarch64_spec_start_bits(SPEC_STORE_ON) == BIT(12));
    f.spsr = 0x60000000;
    aarch64_spec_wish(SPEC_STORE_ON, &f);
    EXPECT(f.spsr == (0x60000000 | BIT(12)));
    aarch64_spec_wish(SPEC_STORE_OFF | SPEC_STORE_HELD, &f);
    EXPECT(f.spsr == 0x60000000);
    aarch64_spec_wish(SPEC_STORE_ON, NULL);

    g_ids[0] = 0x410FD083, g_ids[1] = 0x2222, g_ids[4] = 0;     /* then a Cortex-A72: nobody has the bit any more */
    g_store_word = 0;                                           /* whose firmware keeps stores in order */
    aarch64_spec_cpu_start();
    EXPECT(aarch64_spec_user_bits(0) == 0 && aarch64_spec_start_bits(SPEC_STORE_ON) == 0);
    EXPECT(aarch64_spec_has() == SPEC_STORE_KEPT && spec_control_state(0, SPEC_STORE_KEPT, 0) == DISABLE);
    g_store_word = -1;                                          /* and one whose firmware does not */
    aarch64_spec_cpu_start();
    EXPECT(aarch64_spec_has() == 0 && spec_control_state(0, 0, 0) == ENABLE);

    ceeS_PLAN = fresh;                          /* firmware that keeps every core's in order */
    g_log[0] = '\0';
    g_store_word = 0;
    aarch64_spec_init(0);
    EXPECT(strstr(g_log, "between programs, store bypass off\n") != NULL);
    ceeS_PLAN = fresh;                          /* and says of others that they need nothing */
    g_store_word = 1;
    aarch64_spec_init(0);
    EXPECT(aarch64_spec_has() == SPEC_STORE_SAFE);
    g_store_word = -1;
}

static const struct host_test tests[] = {
    { "spec every x86 processor gets what it offers and no more", every_x86_processor_gets_what_it_offers_and_no_more },
    { "spec a thread has what it asked for and no other", a_thread_has_what_it_asked_for_and_no_other },
    { "spec the rules hold for every wish", the_rules_hold_for_every_wish },
    { "spec proc status says it in linuxs words", proc_status_says_it_in_linuxs_words },
    { "spec the guard boots line stands alone", the_guard_boots_line_stands_alone },
    { "spec a guest is kept apart", a_guest_is_kept_apart },
    { "spec no combination of announcements faults or hides", no_combination_of_announcements_faults_or_hides },
    { "spec every arm core gets what it needs", every_arm_core_gets_what_it_needs },
    { "spec a machine that mixes cores serves the neediest", a_machine_that_mixes_cores_serves_the_neediest },
    { "spec a program owns its bit where every core has it", a_program_owns_its_bit_where_every_core_has_it },
    { "spec firmware that does not know the calls is not given them", firmware_that_does_not_know_the_calls_is_not_given_them },
};

int main(void)
{
    harness_klog_hook = keep;
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
