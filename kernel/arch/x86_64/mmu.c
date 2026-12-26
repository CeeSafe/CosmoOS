/*
 * mmu.c - 4-level page tables for x86-64: the arch/mmu.h implementation.
 *
 * Tables are reached through the direct map, so every table page must be RAM the direct map covers. That holds by
 * construction: before the VMM takes over only frames below the loader's hhdm_size are allocatable, and afterwards
 * the direct map covers all RAM.
 *
 * Intermediate entries are always present+writable and never NX; the leaf carries the effective permissions. Large
 * pages are used only when the caller allows them and alignment permits. Empty intermediate tables are not reclaimed
 * on unmap (documented gap).
 */

#include <kernel/kernel.h>
#include <kernel/errno.h>
#include <kernel/ipi.h>
#include <kernel/lockdep.h>
#include <kernel/lockup.h>
#include <kernel/log.h>
#include <kernel/printf.h>
#include <kernel/thread.h>
#include <kernel/page.h>
#include <kernel/panic.h>
#include <kernel/percpu.h>
#include <kernel/pmm.h>
#include <kernel/spinlock.h>
#include <kernel/string.h>
#include <kernel/timer.h>

#include <arch/cpu.h>
#include <arch/mmu.h>

#include <x86/cpu.h>
#include <x86/paging.h>
#include <x86/pti.h>

#define LEVEL_PML4 4u
#define LEVEL_PDPT 3u
#define LEVEL_PD   2u
#define LEVEL_PT   1u

/* Bytes covered by one entry at each level. */
static const uint64_t level_size[5] = {
    0,
    (uint64_t)1 << 12,  /* PT   */
    (uint64_t)1 << 21,  /* PD   */
    (uint64_t)1 << 30,  /* PDPT */
    (uint64_t)1 << 39,  /* PML4 */
};

static bool g_probed;
static bool g_has_1g;

/*
 * W^X is not optional. Without NX every writable mapping would be executable, so a processor that lacks it is refused
 * here, before any kernel-owned table exists. The loader checks the same bit earlier and reports it on the firmware
 * console; this is the second line.
 */
static void probe(void)
{
    if (g_probed)
        return;
    struct cpuid_regs r;
    bool has_nx = false;
    cpuid(0x80000000u, 0, &r);
    if (r.eax >= 0x80000001u) {
        cpuid(0x80000001u, 0, &r);
        g_has_1g = (r.edx & (1u << 26)) != 0;
        has_nx = (r.edx & (1u << 20)) != 0;
    }
    if (!has_nx)
        panic("mmu: processor has no NX support; W^X cannot be enforced, refusing to continue");
    if ((rdmsr(MSR_EFER) & EFER_NXE) == 0)
        panic("mmu: EFER.NXE is clear; CPU init must enable it before paging setup");
    g_probed = true;
}

static inline pte_t *table_at(paddr_t pa)
{
    KASSERT(phys_in_direct_map(pa));
    return (pte_t *)phys_to_virt(pa);
}

/* A PROT_NONE page: the frame stays, the hardware sees a not-present entry, this software bit (ignored by the CPU
 * when P is clear) tells the walker it is a leaf (docs/kernel/memory/design.md §6.2). */
#define PTE_SW_NONE (1ULL << 9)

static inline bool pte_sw_present(pte_t e)
{
    return (e & (PTE_P | PTE_SW_NONE)) != 0;
}

/* The address in such an entry stands inverted: a processor with L1TF reads the first-level cache at a not-present
 * entry's address before it looks at P, and there is no memory at an address whose top bits are all set
 * (docs/kernel/security/speculation.md). The two that turn it around: */
static inline paddr_t pte_pa(pte_t e)
{
    return ((e & PTE_P) ? e : ~e) & PTE_ADDR_MASK;
}
static inline pte_t pte_make(paddr_t pa, pte_t flags)
{
    return (((flags & PTE_P) ? pa : ~pa) & PTE_ADDR_MASK) | flags;
}

static pte_t leaf_flags(vm_prot_t prot, vm_cache_t cache, unsigned flags, bool large)
{
    pte_t f = (prot & (VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXEC)) ? PTE_P : PTE_SW_NONE;
    if (prot & VM_PROT_WRITE)
        f |= PTE_RW;
    if (!(prot & VM_PROT_EXEC))
        f |= PTE_NX;
    if (flags & ARCH_MMU_MAP_GLOBAL)
        f |= PTE_G;
    if (flags & ARCH_MMU_MAP_USER)
        f |= PTE_US;
    if (large)
        f |= PTE_PS;
    switch (cache) {
    case VM_CACHE_UC: f |= PTE_PCD | PTE_PWT; break;
    case VM_CACHE_WT: f |= PTE_PWT; break;
    case VM_CACHE_WB:
    default: break;
    }
    return f;
}

struct walk {
    pte_t *entry;    /* the deepest entry examined */
    unsigned level;  /* level of that entry */
    bool present;
    bool leaf;       /* present and terminal (PS or PT level) */
};

static void walk(const struct arch_mmu_context *ctx, vaddr_t va, struct walk *w)
{
    pte_t *t = table_at(ctx->root);
    pte_t *e = &t[PML4_INDEX(va)];
    w->level = LEVEL_PML4;
    w->entry = e;
    w->present = (*e & PTE_P) != 0;
    w->leaf = false;
    if (!w->present)
        return;

    for (unsigned level = LEVEL_PDPT; level >= LEVEL_PT; level--) {
        t = table_at(*e & PTE_ADDR_MASK);
        unsigned idx = level == LEVEL_PDPT ? PDPT_INDEX(va) : level == LEVEL_PD ? PD_INDEX(va) : PT_INDEX(va);
        e = &t[idx];
        w->entry = e;
        w->level = level;
        w->present = level == LEVEL_PT ? pte_sw_present(*e) : (*e & PTE_P) != 0;
        if (!w->present)
            return;
        if (level == LEVEL_PT || (*e & PTE_PS)) {
            w->leaf = true;
            return;
        }
    }
}

/* Descend to `target_level`, creating tables. Returns the entry pointer at that level, or NULL with *rc set on
 * conflict/OOM. Intermediate entries for user mappings carry U/S (the leaf decides the rest); kernel intermediates
 * never do. */
static bool g_user_contexts_exist;   /* set by the first arch_mmu_context_init_user */

static pte_t *descend(struct arch_mmu_context *ctx, vaddr_t va, unsigned target_level, bool user, int *rc)
{
    pte_t *t = table_at(ctx->root);
    pte_t *e = &t[PML4_INDEX(va)];

    for (unsigned level = LEVEL_PML4; level > target_level; level--) {
        if ((*e & PTE_P) == 0) {
            /* Invariant P9: a kernel-half PML4 entry created after a user root copied the kernel half would be
             * missing from that root. vmm_init pre-populates the arena's slots. */
            if (level == LEVEL_PML4 && !user && g_user_contexts_exist && va >= arch_mmu_kernel_base())
                panic("mmu: kernel-half PML4 entry for %p created after the first user space (P9)", (void *)va);
            paddr_t child = mmu_table_take(ctx);
            if (child == 0) {
                *rc = -ENOMEM;
                return NULL;
            }
            *e = child | PTE_P | PTE_RW | (user ? PTE_US : 0);
            if (level == LEVEL_PML4 && user && x86_pti_on)
                e[PT_ENTRIES] = *e;   /* the program's own table, on the page after */
        } else if (level != LEVEL_PML4 && (*e & PTE_PS)) {
            *rc = -EEXIST; /* a large page already covers this range */
            return NULL;
        }
        t = table_at(*e & PTE_ADDR_MASK);
        unsigned next = level - 1;
        unsigned idx = next == LEVEL_PDPT ? PDPT_INDEX(va) : next == LEVEL_PD ? PD_INDEX(va) : PT_INDEX(va);
        e = &t[idx];
    }
    return e;
}

int arch_mmu_context_init(struct arch_mmu_context *ctx)
{
    probe();
    /* The root must sit below 4 GiB: the AP trampoline loads it into
     * CR3 from 32-bit protected mode before entering long mode. */
    struct page *page = pmm_alloc_pages(x86_pti_on, PMM_FLAGS_ZERO | PMM_FLAGS_ZONE_DMA32);   /* on: two, the first even */
    if (page == NULL)
        return -ENOMEM;
    page->flags |= PG_PAGETABLE;
    ctx->root = page_to_phys(page);
    return 0;
}

int arch_mmu_context_init_user(struct arch_mmu_context *ctx, const struct arch_mmu_context *kernel)
{
    int rc = arch_mmu_context_init(ctx);
    if (rc)
        return rc;
    /* Kernel half: share the kernel's PDPTs. Those PML4 entries are
     * fixed after vmm_init (invariant P9), so the copy stays valid. */
    pte_t *dst = table_at(ctx->root);
    const pte_t *src = table_at(kernel->root);
    for (unsigned i = PT_ENTRIES / 2; i < PT_ENTRIES; i++)
        dst[i] = src[i];
    if (x86_pti_on)
        x86_pti_fill(dst + PT_ENTRIES);
    g_user_contexts_exist = true;
    return 0;
}

void arch_mmu_invalidate_asid(const struct arch_mmu_context *ctx, cpumask_t cpus)
{
    if (!x86_cpu_info()->pcide) {
        /* No tags: every switch away from a space already dropped its
         * translations, so no CPU holds any of a space running nowhere. */
        KASSERT(ctx->asid == 0);
        (void)cpus;
        return;
    }
    if (ctx->asid == 0)
        return;   /* never tagged: nothing was cached under a tag of its own */
    /* The whole tag on every CPU that ran the space (INVPCID reaches only its own CPU, unlike AArch64's broadcast
     * TLBI). The current tag is the right one after a rollover too: see the AArch64 note -- a CPU still holding an
     * older tag of this space would still be running it. */
    arch_mmu_shootdown_cpus(ctx, 0, ~(size_t)0 & ~(size_t)(PAGE_SIZE - 1), cpus);
}

int arch_mmu_prepopulate(struct arch_mmu_context *ctx, vaddr_t va, size_t len)
{
    vaddr_t end = va + len;
    for (vaddr_t v = va & ~(level_size[LEVEL_PML4] - 1); v < end; v += level_size[LEVEL_PML4]) {
        int rc = 0;
        if (descend(ctx, v, LEVEL_PDPT, false, &rc) == NULL)
            return rc;
    }
    return 0;
}

static void free_table_tree(paddr_t table_pa, unsigned level)
{
    pte_t *t = table_at(table_pa);
    if (level > LEVEL_PT) {
        for (unsigned i = 0; i < PT_ENTRIES; i++) {
            if ((t[i] & PTE_P) == 0 || (t[i] & PTE_PS))
                continue;
            free_table_tree(t[i] & PTE_ADDR_MASK, level - 1);
        }
    }
    struct page *page = phys_to_page(table_pa);
    KASSERT(page != NULL && (page->flags & PG_PAGETABLE));
    page->flags &= ~PG_PAGETABLE;
    pmm_free_page(page);
}

void arch_mmu_context_destroy(struct arch_mmu_context *ctx)
{
    KASSERT(ctx->root != 0);
    KASSERT((read_cr3() & CR3_ADDR_MASK) != ctx->root);

    /* Lower half only: the upper-half PDPTs belong to the kernel. */
    pte_t *pml4 = table_at(ctx->root);
    for (unsigned i = 0; i < PT_ENTRIES / 2; i++) {
        if ((pml4[i] & PTE_P) == 0)
            continue;
        free_table_tree(pml4[i] & PTE_ADDR_MASK, LEVEL_PDPT);
        pml4[i] = 0;
    }
    if (x86_pti_on)
        memset(pml4 + PT_ENTRIES, 0, PAGE_SIZE);   /* no copy of what is freed */

    struct page *root = phys_to_page(ctx->root);
    KASSERT(root != NULL);
    root->flags &= ~PG_PAGETABLE;
    pmm_free_pages(root, x86_pti_on);
    ctx->root = 0;
}

/* --- cross-CPU shootdown --- */

static spinlock_t g_shootdown_lock = SPINLOCK_INIT("shootdown");
static vaddr_t g_shootdown_va;
static size_t g_shootdown_len;
static uint16_t g_shootdown_tag;   /* the space's PCID; 0: the kernel's, or no tags */
static paddr_t g_shootdown_root;   /* and its tables: a CPU running it may hold it under an older tag */
/* Which shootdown this is; the CPUs that must answer it; and for each the last that it answered. When the deadline
 * passes, the panic names those that did not and says what each was doing (docs/testing/flakes.md, "the TLB shootdown
 * deadline"). A CPU answers in the interrupt, or, while it has interrupts masked, in arch_mmu_shootdown_poll: then
 * the interrupt comes when this one is long over, so an answer names what it is for (SMP7). */
static uint32_t g_shootdown_seq, g_shootdown_done[CONFIG_MAX_CPUS];
static cpumask_t g_shootdown_targets;
static struct arch_mmu_shootdown_stats g_shootdown_stats[CONFIG_MAX_CPUS];

#if CONFIG_DEBUG
/* Test knob: the next IPI_TLB_FLUSH this CPU takes spins, interrupts masked, for `ns` before acknowledging -- a CPU
 * that does not answer in time, made to order, so the deadline's report can be proved to name it
 * (tools/tlb-shootdown-diag-probe.py). Never set outside a probe build. */
static uint64_t g_shootdown_test_hold_ns[CONFIG_MAX_CPUS];

void arch_mmu_shootdown_test_hold(unsigned cpu, uint64_t ns)
{
    __atomic_store_n(&g_shootdown_test_hold_ns[cpu], ns, __ATOMIC_RELEASE);
}
#endif

/* Invalidate the pending range and acknowledge. Interrupts are masked. */
static void shootdown_answer(unsigned me)
{
    uint32_t seq = __atomic_load_n(&g_shootdown_seq, __ATOMIC_ACQUIRE);
    if (g_shootdown_done[me] == seq)
        return;   /* the poll was first */
    vaddr_t va = g_shootdown_va;
    size_t len = g_shootdown_len;
    uint16_t tag = g_shootdown_tag;
    barrier();
    if (tag != 0) {
        struct arch_mmu_context c = { 0 };
        c.asid = tag;   /* the tag: a CPU not running the space still holds its entries */
        c.root = g_shootdown_root;
        arch_mmu_invalidate(&c, va, len);
    } else {
        arch_mmu_invalidate(NULL, va, len);
    }
    g_shootdown_stats[me].handled++;
#if CONFIG_DEBUG
    uint64_t hold = __atomic_exchange_n(&g_shootdown_test_hold_ns[me], 0, __ATOMIC_ACQ_REL);
    if (hold) {
        uint64_t end = clock_now_ns() + hold;
        while (clock_now_ns() < end)
            arch_cpu_relax();
    }
#endif
    __atomic_store_n(&g_shootdown_done[me], seq, __ATOMIC_RELEASE);
}

void arch_mmu_shootdown_ipi_handler(void)
{
    shootdown_answer(arch_cpu_id());
}

/* For a CPU that waits or works long with interrupts masked. Nobody shoots down before the CPUs are numbered. */
void arch_mmu_shootdown_poll(void)
{
    if (__atomic_load_n(&g_shootdown_targets, __ATOMIC_RELAXED) != 0 && !arch_irq_enabled() &&
        (__atomic_load_n(&g_shootdown_targets, __ATOMIC_RELAXED) & CPUMASK_OF(arch_cpu_id())))
        shootdown_answer(arch_cpu_id());
}

static cpumask_t shootdown_missing(cpumask_t of, uint32_t seq)
{
    cpumask_t missing = 0;
    for (; of != 0; of &= of - 1)
        if (__atomic_load_n(&g_shootdown_done[__builtin_ctzll(of)], __ATOMIC_ACQUIRE) != seq)
            missing |= of & -of;
    return missing;
}

/*
 * The deadline's report: for each CPU that has not acknowledged, what it is running, whether it is in an interrupt or
 * has preemption off, when its tick last ran, and -- by the lockup unit's NMI sample, which a CPU with interrupts
 * masked still answers -- where it is now. Then the panic, naming them. Called with g_shootdown_lock held and
 * preemption off, interrupts on; nothing here waits for a silent CPU beyond the sample's own 5 ms bound.
 */
static void shootdown_report_missing(vaddr_t va, size_t len, cpumask_t missing, unsigned targets)
{
    char names[CONFIG_MAX_CPUS * 4 + 1];
    size_t n = 0;
    kprintf("mmu: TLB shootdown of %p+0x%zx: %u of %u CPUs acknowledged within 1 s\n", (void *)va, len,
            targets - (unsigned)__builtin_popcountll(missing), targets);
    for (unsigned c = 0; c < CONFIG_MAX_CPUS; c++) {
        if (!(missing & CPUMASK_OF(c)))
            continue;
        if (n < sizeof(names) - 4)
            n += (size_t)ksnprintf(names + n, sizeof(names) - n, "%s%u", n ? "," : "", c);
        struct percpu *pc = percpu_get(c);
        if (pc == NULL) {
            kprintf("cpu %u: did not acknowledge; no per-CPU block\n", c);
            continue;
        }
        struct thread *t = pc->current;
        kprintf("cpu %u: did not acknowledge; running thread %u '%s', irq_depth %u, preempt_count %d, "
                "last tick %llu ms ago at pc %p\n",
                c, t ? (unsigned)t->tid : 0u, t ? t->name : "(none)", pc->irq_depth, pc->preempt_count,
                (unsigned long long)(clock_since_ns(pc->last_tick_ns) / 1000000), (void *)pc->last_tick_pc);
        struct cpu_sample smp;
        if (lockup_sample_cpu(c, LOCKUP_SAMPLE_TIMEOUT_NS, &smp))
            lockup_print_sample(c, &smp);
        else
            kprintf("cpu %u: no answer to a sample in %llu ms\n", c,
                    (unsigned long long)(LOCKUP_SAMPLE_TIMEOUT_NS / 1000000));
        lockdep_dump_held_cpu(c);   /* bounded snapshot: never waits for a silent CPU */
    }
    spin_unlock(&g_shootdown_lock);
    panic("mmu: TLB shootdown of %p+0x%zx acknowledged by %u of %u CPUs; not by cpu %s", (void *)va, len,
          targets - (unsigned)__builtin_popcountll(missing), targets, names);
}

void arch_mmu_shootdown(const struct arch_mmu_context *ctx, vaddr_t va, size_t len)
{
    arch_mmu_shootdown_cpus(ctx, va, len, CPUMASK_ALL);
}

void arch_mmu_shootdown_cpus(const struct arch_mmu_context *ctx, vaddr_t va, size_t len, cpumask_t cpus)
{
    /* Preemption off from "not me" to the local flush: the CPU excluded from the interrupts must be the CPU that
     * flushes itself (S25). The wait below spins with interrupts on, which preemption off allows. */
    preempt_disable();
    cpumask_t others = cpus & cpu_online_mask() & ~CPUMASK_OF(arch_cpu_id());
    unsigned targets = (unsigned)__builtin_popcountll(others);

    if (targets == 0) {
        arch_mmu_invalidate(ctx, va, len);
        preempt_enable();
        return;
    }

    /* Waiting with interrupts disabled would deadlock against a target that is itself spinning with interrupts off;
     * the caller must have released any such lock. */
    KASSERT(arch_irq_enabled());

    spin_lock(&g_shootdown_lock); /* preemption off, interrupts on */
    g_shootdown_va = va;
    g_shootdown_len = len;
    g_shootdown_tag = (x86_cpu_info()->pcide && ctx != NULL) ? (uint16_t)__atomic_load_n(&ctx->asid, __ATOMIC_RELAXED) : 0;
    g_shootdown_root = ctx != NULL ? ctx->root : 0;
    uint32_t seq = g_shootdown_seq + 1;
    __atomic_store_n(&g_shootdown_seq, seq, __ATOMIC_RELEASE);
    __atomic_store_n(&g_shootdown_targets, others, __ATOMIC_RELEASE);
    g_shootdown_stats[arch_cpu_id()].initiated++;

    for (unsigned c = 0; c < CONFIG_MAX_CPUS; c++)
        if (others & CPUMASK_OF(c))
            ipi_send(c, IPI_TLB_FLUSH);
    arch_mmu_invalidate(ctx, va, len);

    uint64_t deadline = clock_deadline_ns(1000000000ULL);   /* the bound is a defect's, not a test's: unchanged */
    unsigned looks = 0;
    while (shootdown_missing(others, seq) != 0) {
        if (clock_deadline_passed(deadline)) {
            cpumask_t missing = shootdown_missing(others, seq);
            if (missing == 0)
                break;   /* the last acknowledgement landed on the deadline */
            shootdown_report_missing(va, len, missing, targets);
        }
        arch_cpu_relax_long(&looks);
    }
    __atomic_store_n(&g_shootdown_targets, 0, __ATOMIC_RELAXED);
    g_shootdown_stats[arch_cpu_id()].acks_received += targets;
    spin_unlock(&g_shootdown_lock);
    preempt_enable();
}

void arch_mmu_shootdown_stats(struct arch_mmu_shootdown_stats *out)
{
    *out = g_shootdown_stats[raw_cpu_id()];   /* a statistic: some CPU's counters */
}

int arch_mmu_map(struct arch_mmu_context *ctx, vaddr_t va, paddr_t pa, size_t len,
                 vm_prot_t prot, vm_cache_t cache, unsigned flags)
{
    probe();
    if (!is_page_aligned(va) || !is_page_aligned(pa) || !is_page_aligned(len) || len == 0)
        return -EINVAL;
    if (prot == VM_PROT_NONE)
        return -EINVAL;

    vaddr_t end = va + len;
    while (va < end) {
        size_t remaining = end - va;
        unsigned level = LEVEL_PT;

        if (flags & ARCH_MMU_MAP_LARGE) {
            if (g_has_1g && (va & (PAGE_1G_SIZE - 1)) == 0 && (pa & (PAGE_1G_SIZE - 1)) == 0 &&
                remaining >= PAGE_1G_SIZE)
                level = LEVEL_PDPT;
            else if ((va & (PAGE_2M_SIZE - 1)) == 0 && (pa & (PAGE_2M_SIZE - 1)) == 0 &&
                     remaining >= PAGE_2M_SIZE)
                level = LEVEL_PD;
        }

        int rc = 0;
        pte_t *e = descend(ctx, va, level, (flags & ARCH_MMU_MAP_USER) != 0, &rc);
        if (e == NULL)
            return rc;
        if (pte_sw_present(*e))
            return -EEXIST;   /* a PROT_NONE page is occupied too */

        *e = pte_make(pa, leaf_flags(prot, cache, flags, level != LEVEL_PT));

        va += level_size[level];
        pa += level_size[level];
    }
    return 0;
}

/* Advance va to the start of the next entry at `level`. */
static vaddr_t next_boundary(vaddr_t va, unsigned level)
{
    uint64_t sz = level_size[level];
    return (va & ~(sz - 1)) + sz;
}

int arch_mmu_unmap(struct arch_mmu_context *ctx, vaddr_t va, size_t len)
{
    if (!is_page_aligned(va) || !is_page_aligned(len))
        return -EINVAL;

    vaddr_t start = va;
    vaddr_t end = va + len;

    /* Pass 1: refuse before changing anything if a large page would be split. */
    for (vaddr_t v = va; v < end;) {
        struct walk w;
        walk(ctx, v, &w);
        if (!w.present) {
            v = next_boundary(v, w.level);
            continue;
        }
        uint64_t sz = level_size[w.level];
        if ((v & (sz - 1)) != 0 || end - v < sz)
            return -EINVAL;
        v += sz;
    }

    for (vaddr_t v = va; v < end;) {
        struct walk w;
        walk(ctx, v, &w);
        if (!w.present) {
            v = next_boundary(v, w.level);
            continue;
        }
        *w.entry = 0;
        v += level_size[w.level];
    }

    arch_mmu_invalidate(ctx, start, len);
    return 0;
}

int arch_mmu_protect(struct arch_mmu_context *ctx, vaddr_t va, size_t len, vm_prot_t prot)
{
    if (!is_page_aligned(va) || !is_page_aligned(len))
        return -EINVAL;

    vaddr_t end = va + len;
    for (vaddr_t v = va; v < end;) {
        struct walk w;
        walk(ctx, v, &w);
        if (!w.present) {
            v = next_boundary(v, w.level);
            continue;
        }
        uint64_t sz = level_size[w.level];
        if ((v & (sz - 1)) != 0 || end - v < sz)
            return -EINVAL;
        v += sz;
    }

    for (vaddr_t v = va; v < end;) {
        struct walk w;
        walk(ctx, v, &w);
        if (!w.present) {
            v = next_boundary(v, w.level);
            continue;
        }
        pte_t keep = *w.entry & (PTE_PS | PTE_G | PTE_PCD | PTE_PWT | PTE_US | PTE_A | PTE_D);
        pte_t f = (prot & (VM_PROT_READ | VM_PROT_WRITE | VM_PROT_EXEC)) ? PTE_P : PTE_SW_NONE;
        if (prot & VM_PROT_WRITE)
            f |= PTE_RW;
        if (!(prot & VM_PROT_EXEC))
            f |= PTE_NX;
        *w.entry = pte_make(pte_pa(*w.entry), keep | f);
        v += level_size[w.level];
    }

    arch_mmu_invalidate(ctx, va, len);
    return 0;
}

size_t arch_mmu_absent_span(const struct arch_mmu_context *ctx, vaddr_t va)
{
    struct walk w;
    walk(ctx, va, &w);
    if (w.present)
        return 0;
    uint64_t sz = level_size[w.level];
    return (size_t)(sz - (va & (sz - 1)));
}

bool arch_mmu_query(const struct arch_mmu_context *ctx, vaddr_t va, paddr_t *pa,
                    vm_prot_t *prot, vm_cache_t *cache, size_t *page_size)
{
    struct walk w;
    walk(ctx, va, &w);
    if (!w.present || !w.leaf)
        return false;

    pte_t e = *w.entry;
    uint64_t sz = level_size[w.level];

    if (pa)
        *pa = (pte_pa(e) & ~(sz - 1)) | (va & (sz - 1));
    if (prot) {
        vm_prot_t p = VM_PROT_NONE;
        if (e & PTE_P) {
            p = VM_PROT_READ;
            if (e & PTE_RW)
                p |= VM_PROT_WRITE;
            if ((e & PTE_NX) == 0)
                p |= VM_PROT_EXEC;
        }
        if (e & PTE_US)
            p |= VM_PROT_USER;
        *prot = p;
    }
    if (cache) {
        if ((e & (PTE_PCD | PTE_PWT)) == (PTE_PCD | PTE_PWT))
            *cache = VM_CACHE_UC;
        else if (e & PTE_PWT)
            *cache = VM_CACHE_WT;
        else
            *cache = VM_CACHE_WB;
    }
    if (page_size)
        *page_size = (size_t)sz;
    return true;
}

/*
 * Address-space tags are PCIDs (12 bits) where the CPU has PCID and
 * INVPCID (cpu.c sets CR4.PCIDE on every CPU then); none otherwise, and
 * the generic path is "no tag, flush on every switch" -- what TCG, which
 * implements neither, has always run.
 *
 * What changes with tags (MEM-7, roadmap C1):
 * - A switch keeps the incoming tag's entries (CR3 bit 63) unless the
 *   allocator says this CPU must drop every tag first (a rollover).
 * - A user invalidation names the space's tag with INVPCID, so a CPU that
 *   switched away from the space -- and still holds it, which `tlb_cpus`
 *   records -- loses the entries too. INVLPG would reach only the PCID
 *   that CPU is running.
 * - A kernel invalidation drops everything on the CPU, global entries
 *   and every PCID: not all kernel mappings are global (the trampoline's,
 *   for one), and a non-global one is cached once per PCID that ran with
 *   it. Coarser than it need be (MEM-13); no coarser than the untagged
 *   path's flush on every switch.
 */
unsigned arch_mmu_asid_bits(void)
{
    return x86_cpu_info()->pcide ? 12u : 0u;
}

enum { INVPCID_ADDRESS = 0, INVPCID_CONTEXT = 1, INVPCID_ALL = 2, INVPCID_ALL_NONGLOBAL = 3 };

static inline void invpcid(unsigned type, uint64_t pcid, uint64_t va)
{
    struct {
        uint64_t pcid, va;
    } d = { pcid, va };
    __asm__ volatile("invpcid %0, %1" : : "m"(d), "r"((uint64_t)type) : "memory");
}

static uint64_t g_activate_flushes[CONFIG_MAX_CPUS];

uint64_t arch_mmu_activate_flushes(void)
{
    return g_activate_flushes[raw_cpu_id()];   /* a statistic: some CPU's count */
}

void arch_mmu_activate(const struct arch_mmu_context *ctx, bool flush)
{
    if (!x86_cpu_info()->pcide) {
        /* CR3[11:0] must be zero and a load flushes every non-global translation -- which is what `flush` asks for
         * and this machine cannot avoid. */
        KASSERT(ctx->asid == 0);
        (void)flush;
        g_activate_flushes[arch_cpu_id()]++;
        __asm__ volatile("mov %0, %%cr3" : : "r"(ctx->root) : "memory");
        return;
    }
    KASSERT(ctx->asid < 4096u);
    if (flush) {
        /* Every tag on this CPU, before it uses one of the new generation;
         * global (kernel) entries stay, as they would across a CR3 load. */
        invpcid(INVPCID_ALL_NONGLOBAL, 0, 0);
        g_activate_flushes[arch_cpu_id()]++;
    }
    __asm__ volatile("mov %0, %%cr3" : : "r"(ctx->root | ctx->asid | CR3_NOFLUSH) : "memory");
}

void arch_mmu_invalidate(const struct arch_mmu_context *ctx, vaddr_t va, size_t len)
{
    if (x86_cpu_info()->pcide) {
        uint16_t tag = ctx != NULL ? (uint16_t)__atomic_load_n(&ctx->asid, __ATOMIC_RELAXED) : 0;
        if (tag != 0) {
            /* A user space's tag, current on this CPU or not -- and, when this CPU runs the space, whatever tag it
             * runs it under: a CPU that has not switched since a rollover runs it under the old generation's tag
             * while the space already has a new one elsewhere (the only space such a CPU holds anything of: asid.h).
             * INVLPG reaches the current PCID. */
            bool here = ctx->root != 0 && (read_cr3() & CR3_ADDR_MASK) == ctx->root;
            if (len <= 64 * PAGE_SIZE) {
                for (vaddr_t v = page_align_down(va); v < va + len; v += PAGE_SIZE) {
                    invpcid(INVPCID_ADDRESS, tag, v);
                    if (here)
                        __asm__ volatile("invlpg (%0)" : : "r"(v) : "memory");
                }
            } else {
                invpcid(INVPCID_CONTEXT, tag, 0);
                if (here)
                    __asm__ volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax", "memory");   /* the current PCID */
            }
            return;
        }
        /* The kernel's (or an untagged space's, which has run nowhere):
         * every PCID and the global entries (see arch_mmu_asid_bits). */
        invpcid(INVPCID_ALL, 0, 0);
        return;
    }
    (void)ctx; /* untagged: only the active context can be invalidated on x86 */

    if (len <= 64 * PAGE_SIZE) {
        for (vaddr_t v = page_align_down(va); v < va + len; v += PAGE_SIZE)
            __asm__ volatile("invlpg (%0)" : : "r"(v) : "memory");
        return;
    }

    /* Full flush including global entries: toggle CR4.PGE if enabled, otherwise a CR3 reload suffices. */
    uint64_t cr4 = read_cr4();
    if (cr4 & CR4_PGE) {
        write_cr4(cr4 & ~CR4_PGE);
        write_cr4(cr4);
    } else {
        __asm__ volatile("mov %%cr3, %%rax; mov %%rax, %%cr3" ::: "rax", "memory");
    }
}

size_t arch_mmu_large_page_sizes(void)
{
    probe();
    return PAGE_2M_SIZE | (g_has_1g ? PAGE_1G_SIZE : 0);
}

vaddr_t arch_mmu_kernel_base(void)
{
    return (vaddr_t)X86_KERNEL_BASE;
}

void arch_mmu_near_arena(vaddr_t *lo, vaddr_t *hi)
{
    *lo = (vaddr_t)__kernel_start + (128u << 20);   /* -mcmodel=kernel: anywhere in the top 2 GiB */
    *hi = (vaddr_t)0xFFFFFFFFFF000000ULL;
}

void arch_mmu_sync_icache_user(vaddr_t va, size_t len)
{
    /* x86-64 keeps the instruction cache coherent with data stores made through the same address space; a store
     * followed by a branch to it fetches the new bytes. Nothing to do. */
    (void)va;
    (void)len;
}

void arch_mmu_sync_icache_kernel(vaddr_t va, size_t len)
{
    (void)va;   /* as above: coherent, whichever alias the store used */
    (void)len;
}
