/*
 * test_turn.c - Memory that is writable and executable by turns
 * (kernel/memory/turn.cee; docs/kernel/memory/design.md section 9). The page
 * table entry is the test's, and so is the fault handler around it, which does
 * with vm_face and vm_turn what vmm.c does.
 */

#include "harness.h"

#include <kernel/turn.h>
#include <kernel/vmm.h>

#include <stdint.h>
#include <stdlib.h>

#define PAGE ((vaddr_t)0x5000)
#define CHECK(c) ((c) ? (void)0 : harness_fail(__FILE__, __LINE__, #c))   /* in any function */

static bool g_present;
static vm_prot_t g_entry;     /* what the page table says */
static bool g_synced;         /* the bytes written are what a fetch reads */
static unsigned g_protects;

bool arch_mmu_query(const struct arch_mmu_context *ctx, vaddr_t va, paddr_t *pa, vm_prot_t *prot, vm_cache_t *cache,
                    size_t *page_size)
{
    (void)ctx, (void)cache, (void)page_size;
    CHECK(va == PAGE);
    if (pa)
        *pa = 0;
    if (prot)
        *prot = g_entry;
    return g_present;
}

static void set_entry(vm_prot_t prot)
{
    CHECK((prot & (VM_PROT_WRITE | VM_PROT_EXEC)) != (VM_PROT_WRITE | VM_PROT_EXEC));   /* M53 */
    CHECK((prot & ~VM_PROT_RWX) == 0);
    g_entry = prot;
}

int arch_mmu_protect(struct arch_mmu_context *ctx, vaddr_t va, size_t len, vm_prot_t prot)
{
    (void)ctx;
    CHECK(va == PAGE && len == PAGE_SIZE && g_present);
    CHECK(g_synced || !(prot & VM_PROT_EXEC));   /* made visible first */
    set_entry(prot);
    g_protects++;
    return 0;
}

void arch_mmu_sync_icache_user(vaddr_t va, size_t len)
{
    CHECK(va == PAGE && len == PAGE_SIZE && g_present);
    g_synced = true;
}

/* A fault as vmm.c serves it: false when the program has to end. */
static bool fault(vm_prot_t region, unsigned fl, uintptr_t pc)
{
    unsigned need = (fl & VM_FAULT_WRITE) ? VM_PROT_WRITE : (fl & VM_FAULT_EXEC) ? VM_PROT_EXEC : VM_PROT_READ;
    int turn = vm_turn(NULL, region, PAGE, fl | VM_FAULT_USER, pc);
    if (turn != 0)
        return turn > 0;
    if (!(region & need))
        return false;
    if (!g_present) {
        g_present = true;
        g_synced = false;
    }
    set_entry(vm_face(region));
    return true;
}

/* One access by an instruction at `pc`: how many faults it took, or -1. */
static int access(vm_prot_t region, unsigned fl, uintptr_t pc)
{
    unsigned need = (fl & VM_FAULT_WRITE) ? VM_PROT_WRITE : (fl & VM_FAULT_EXEC) ? VM_PROT_EXEC : VM_PROT_READ;
    int faults = 0;
    while (!g_present || !(g_entry & need)) {
        if (!fault(region, fl | (g_present ? VM_FAULT_PRESENT : 0), pc))
            return -1;
        CHECK(++faults <= 2);   /* never the two turns after each other */
    }
    if (fl & VM_FAULT_WRITE)
        g_synced = false;
    return faults;
}

static void test_bits(void)
{
    for (vm_prot_t p = 0; p < 32; p++) {
        bool both = (p & VM_PROT_WRITE) && (p & VM_PROT_EXEC);
        CHECK(vm_prot_allowed(p) == (!both || (p & VM_PROT_TURNS)));
        CHECK(vm_face(p) == (both ? p & ~VM_PROT_EXEC : p));
    }
}

static void test_turns(void)
{
    const uintptr_t elsewhere = 0x9000;
    g_present = false;
    CHECK(access(VM_PROT_RWX, VM_FAULT_WRITE, elsewhere) == 1);
    CHECK(access(VM_PROT_RWX, VM_FAULT_WRITE, elsewhere) == 0);
    CHECK(access(VM_PROT_RWX, VM_FAULT_EXEC, PAGE) == 1 && g_entry == VM_PROT_RX);
    CHECK(access(VM_PROT_RWX, VM_FAULT_EXEC, PAGE) == 0 && access(VM_PROT_RWX, 0, elsewhere) == 0);
    CHECK(access(VM_PROT_RWX, VM_FAULT_WRITE, elsewhere) == 1 && g_entry == VM_PROT_RW);
    /* A fetch from a page nobody has touched: there, then turned. */
    g_present = false;
    CHECK(access(VM_PROT_RWX, VM_FAULT_EXEC, PAGE) == 2);
    /* An instruction that writes the page it is in, at both of its ends. */
    CHECK(access(VM_PROT_RWX, VM_FAULT_WRITE, PAGE) == -1);
    CHECK(access(VM_PROT_RWX, VM_FAULT_WRITE, PAGE + PAGE_SIZE - 1) == -1);
    CHECK(access(VM_PROT_RWX, VM_FAULT_WRITE, PAGE + PAGE_SIZE) == 1);
    CHECK(access(VM_PROT_RWX, VM_FAULT_EXEC, PAGE) == 1);
    CHECK(access(VM_PROT_RWX, VM_FAULT_WRITE, PAGE - 1) == 1);
}

static void test_others(void)
{
    /* Regions that do not say both, and faults that are not a turn's. */
    unsigned before = g_protects;
    g_present = true;
    g_entry = VM_PROT_READ;
    for (vm_prot_t p = 0; p < 8; p++)
        for (unsigned fl = 0; fl < 32; fl++)
            if ((p & (VM_PROT_WRITE | VM_PROT_EXEC)) != (VM_PROT_WRITE | VM_PROT_EXEC) || !(fl & VM_FAULT_PRESENT) || (fl & VM_FAULT_RESERVED))
                CHECK(vm_turn(NULL, p, PAGE, fl, PAGE) == 0);
    CHECK(vm_turn(NULL, VM_PROT_RWX, PAGE, VM_FAULT_PRESENT | VM_FAULT_USER, PAGE) == 0);   /* a read */
    /* Unmapped by another thread since the fault: run it again. */
    g_present = false;
    CHECK(vm_turn(NULL, VM_PROT_RWX, PAGE, VM_FAULT_PRESENT | VM_FAULT_EXEC, PAGE) == 1);
    CHECK(g_protects == before);
}

/* Any order of reads, writes, fetches and lost pages, the checks above on each. */
static void test_any_order(void)
{
    srand(1);
    g_present = false;
    for (int i = 0; i < 200000; i++) {
        int what = rand() % 16;
        if (what == 0)
            g_present = false;
        else
            CHECK(access(VM_PROT_RWX, what < 6 ? VM_FAULT_WRITE : what < 11 ? VM_FAULT_EXEC : 0, 0x9000) >= 0);
        CHECK(!g_present || !(g_entry & VM_PROT_EXEC) || g_synced);
    }
}

static const struct host_test tests[] = {
    { "turn both is granted by the door's word alone, and shown as one", test_bits },
    { "turn a page is written, run and written", test_turns },
    { "turn other regions and other faults are left alone", test_others },
    { "turn any order of accesses goes on, and no entry is both", test_any_order },
};

int main(void)
{
    return harness_run(tests, sizeof(tests) / sizeof(tests[0]));
}
