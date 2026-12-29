/*
 * svm.c - AMD-V backend for arch/hv.h
 * (docs/kernel-services/virtualization/design.md, "The SVM backend").
 *
 * Per CPU: SVM enabled on first use (EFER.SVME, VM_HSAVE_PA), a host
 * save area and a host VMCB for VMSAVE/VMLOAD. Per VM: a nested page
 * table and an ASID. Per vCPU: one VMCB and the GPR spill block. Every
 * port and MSR is intercepted (all-ones permission maps); the TLB is
 * flushed on every entry. Nothing here is visible above arch/hv.h.
 */

#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/page.h>
#include <kernel/percpu.h>
#include <kernel/pmm.h>
#include <kernel/spinlock.h>
#include <kernel/string.h>
#include <kernel/smp.h>

#include <arch/hv.h>
#include <arch/irq.h>

#include <x86/cpu.h>
#include <x86/fpu.h>
#include <arch/hv_backend.h>
#include <x86/hvseg.h>
#include <x86/svm.h>

#define SVM_ASIDS_MAX 64u
#define IOPM_BYTES    (12u * 1024u)   /* 65536 ports, one bit each (+ slack the hardware reads) */
#define MSRPM_BYTES   (8u * 1024u)

#ifndef CR0_ET
#define CR0_ET (1ull << 4)
#endif
#ifndef CR0_NW
#define CR0_NW (1ull << 29)
#endif
#ifndef CR0_CD
#define CR0_CD (1ull << 30)
#endif
#define EFER_KNOWN (EFER_SCE | EFER_LME | EFER_LMA | EFER_NXE | EFER_SVME | (1ull << 13) | (1ull << 14) | (1ull << 15))
/* Segment attributes cross the interface in the neutral descriptor
 * layout (uapi COSMO_SEG_*); x86/hvseg.h packs and unpacks the VMCB's. */

struct arch_hv_vm {
    paddr_t ncr3;
    uint32_t asid;
    cpumask_t ran_on;      /* CPUs that have entered this VM */
};

struct arch_hv_vcpu {
    struct vmcb *vmcb;
    paddr_t vmcb_pa;
    struct svm_gprs gprs;
    struct arch_hv_vm *vm;
    struct hv_kick *kick;     /* the owner's stop handshake, or NULL (kernel/hvkick.h) */
    uint64_t guest_xcr0;      /* the guest's XCR0, installed around every VMRUN (XSETBV is intercepted) */
    void *fpu_raw;            /* kmalloc block behind `fpu` */
    uint8_t *fpu;             /* the guest's x87/SSE/AVX state, x86_fpu_info()->area_size bytes, 64-aligned */
    int offered;
    unsigned unknown_exits;
};

#define CR4_OSXSAVE_ (1ull << 18)

static void skip_instruction(struct arch_hv_vcpu *v, uint64_t next_rip);
static int svm_be_probe(struct hv_caps *out);
static int svm_be_vm_create(struct arch_hv_vm **out);
static void svm_be_vm_destroy(struct arch_hv_vm *vm);
static int svm_be_vm_map(struct arch_hv_vm *vm, uint64_t gpa, paddr_t hpa, size_t len, unsigned prot);
static int svm_be_vm_unmap(struct arch_hv_vm *vm, uint64_t gpa, size_t len);
static bool svm_be_vm_query(struct arch_hv_vm *vm, uint64_t gpa, paddr_t *hpa);
static int svm_be_vcpu_create(struct arch_hv_vm *vm, unsigned index, struct arch_hv_vcpu **out);
static void svm_be_vcpu_destroy(struct arch_hv_vcpu *v);
static bool svm_be_vcpu_xstate_enabled(struct arch_hv_vcpu *v);
static void svm_be_vcpu_get_state(struct arch_hv_vcpu *v, struct cosmo_vcpu_regs *o);
static int svm_be_vcpu_set_state(struct arch_hv_vcpu *v, const struct cosmo_vcpu_regs *i);
static uint64_t svm_be_vcpu_guest_efer(struct arch_hv_vcpu *v);
static int svm_be_vcpu_set_guest_efer(struct arch_hv_vcpu *v, uint64_t efer);
static int svm_be_vcpu_msr(struct arch_hv_vcpu *v, uint32_t index, bool write, uint64_t *value);
static uint64_t svm_be_vcpu_read_gpr(struct arch_hv_vcpu *v, unsigned index);
static void svm_be_vcpu_write_gpr(struct arch_hv_vcpu *v, unsigned index, uint64_t value);
static void svm_be_vcpu_advance_rip(struct arch_hv_vcpu *v, unsigned bytes);
static void svm_be_vcpu_set_rip(struct arch_hv_vcpu *v, uint64_t rip);
static uint64_t svm_be_vcpu_rip(struct arch_hv_vcpu *v);
static void svm_be_vcpu_write_rax(struct arch_hv_vcpu *v, uint64_t value, unsigned size);
static void svm_be_vcpu_set_irq(struct arch_hv_vcpu *v, int vector);

static bool svm_be_vcpu_timer_deadline(struct arch_hv_vcpu *v, uint64_t *host_ticks)
{
    (void)v;
    (void)host_ticks;
    return false;
}

static int svm_be_vcpu_irq_delivered(struct arch_hv_vcpu *v);
static void svm_be_vcpu_inject_exception(struct arch_hv_vcpu *v, uint8_t vector, bool has_error, uint32_t error);
static int svm_be_vcpu_run(struct arch_hv_vcpu *v, struct hv_exit *out);

struct svm_cpu {
    bool enabled;
    paddr_t hsave_pa;
    paddr_t host_vmcb_pa;
};

static struct hv_caps g_caps = { .present = false, .name = "none" };
static paddr_t g_iopm_pa, g_msrpm_pa;
static uint64_t g_asid_used;               /* bit i: ASID i in use (bit 0 always set) */
static bool g_decode_assists;              /* IOIO's EXITINFO1 names the segment of OUTS */
static spinlock_t g_asid_lock = SPINLOCK_INIT("svm-asid");
static struct svm_cpu g_cpus[CONFIG_MAX_CPUS];

/* --- probe and per-CPU enable --- */

static paddr_t alloc_pages_filled(unsigned order, size_t bytes, int fill)
{
    struct page *pg = pmm_alloc_pages(order, PMM_FLAGS_ZERO);
    if (pg == NULL)
        return 0;
    memset(phys_to_virt(page_to_phys(pg)), fill, bytes);
    return page_to_phys(pg);
}

static int svm_be_probe(struct hv_caps *out)
{
    struct cpuid_regs r;
    cpuid(0x80000000u, 0, &r);
    bool svm = false;
    if (r.eax >= CPUID_SVM_FEATURES) {
        cpuid(CPUID_EXT_FEATURES, 0, &r);
        svm = (r.ecx & CPUID_EXT_ECX_SVM) != 0;
    }
    if (!svm) {
        *out = g_caps;
        return -ENOTSUP;
    }
    if (rdmsr(MSR_VM_CR) & VM_CR_SVMDIS) {
        kwarn("svm: disabled by firmware (VM_CR.SVMDIS)");
        *out = g_caps;
        return -ENOTSUP;
    }
    cpuid(CPUID_SVM_FEATURES, 0, &r);
    unsigned nasid = r.ebx;
    bool np = (r.edx & CPUID_SVM_EDX_NP) != 0;
    if (!np || nasid < 2) {
        kwarn("svm: present but without nested paging (%u ASIDs); not used", nasid);
        *out = g_caps;
        return -ENOTSUP;
    }
    g_iopm_pa = alloc_pages_filled(2, IOPM_BYTES, 0xFF);    /* 16 KiB, 12 used */
    g_msrpm_pa = alloc_pages_filled(1, MSRPM_BYTES, 0xFF);  /* 8 KiB */
    if (g_iopm_pa == 0 || g_msrpm_pa == 0)
        return -ENOMEM;
    g_asid_used = 1;   /* ASID 0 is the host's */
    g_caps.present = true;
    g_caps.name = "svm";
    g_caps.max_asids = nasid < SVM_ASIDS_MAX ? nasid : SVM_ASIDS_MAX;
    g_caps.nested_paging = true;
    g_caps.real_mode_guest = true;   /* SVM runs the reset state as it is */
    g_caps.map_prot = true;
    g_caps.large_pages = true;
    g_caps.max_vcpus = 0;            /* no backend limit below the manager's */
    g_caps.inject_irq = true;        /* event injection at VM entry */
    g_decode_assists = (r.edx & CPUID_SVM_EDX_DECODE) != 0;
    kinfo("svm: AMD-V with nested paging, %u ASIDs usable%s%s", g_caps.max_asids - 1,
          (r.edx & CPUID_SVM_EDX_NRIP) ? ", nrip" : "", (r.edx & CPUID_SVM_EDX_DECODE) ? ", decode-assists" : "");
    *out = g_caps;
    return 0;
}

/* Interrupts disabled. Enables SVM on this CPU the first time it runs a guest. */
static struct svm_cpu *enable_this_cpu(void)
{
    struct svm_cpu *c = &g_cpus[this_cpu()->cpu_id];
    if (c->enabled)
        return c;
    struct page *hsave = pmm_alloc_page(PMM_FLAGS_ZERO);
    struct page *hvmcb = pmm_alloc_page(PMM_FLAGS_ZERO);
    if (hsave == NULL || hvmcb == NULL) {
        if (hsave)
            pmm_free_page(hsave);
        if (hvmcb)
            pmm_free_page(hvmcb);
        return NULL;
    }
    c->hsave_pa = page_to_phys(hsave);
    c->host_vmcb_pa = page_to_phys(hvmcb);
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_SVME);
    wrmsr(MSR_VM_HSAVE_PA, c->hsave_pa);
    c->enabled = true;
    return c;
}

/* --- VM: nested table + ASID --- */

static int asid_alloc(uint32_t *out)
{
    arch_irq_state_t s = spin_lock_irqsave(&g_asid_lock);
    for (uint32_t i = 1; i < g_caps.max_asids; i++) {
        if (!(g_asid_used & (1ull << i))) {
            g_asid_used |= 1ull << i;
            spin_unlock_irqrestore(&g_asid_lock, s);
            *out = i;
            return 0;
        }
    }
    spin_unlock_irqrestore(&g_asid_lock, s);
    return -ENOSPC;
}

static void asid_free(uint32_t asid)
{
    arch_irq_state_t s = spin_lock_irqsave(&g_asid_lock);
    g_asid_used &= ~(1ull << asid);
    spin_unlock_irqrestore(&g_asid_lock, s);
}

static int svm_be_vm_create(struct arch_hv_vm **out)
{
    if (!g_caps.present)
        return -ENOTSUP;
    struct arch_hv_vm *vm = kzalloc(sizeof(*vm));
    if (vm == NULL)
        return -ENOMEM;
    int rc = asid_alloc(&vm->asid);
    if (rc) {
        kfree(vm);
        return rc;
    }
    vm->ncr3 = npt_create();
    if (vm->ncr3 == 0) {
        asid_free(vm->asid);
        kfree(vm);
        return -ENOMEM;
    }
    *out = vm;
    return 0;
}

static void svm_be_vm_destroy(struct arch_hv_vm *vm)
{
    if (vm == NULL)
        return;
    npt_destroy(vm->ncr3);
    asid_free(vm->asid);
    kfree(vm);
}

static int svm_be_vm_map(struct arch_hv_vm *vm, uint64_t gpa, paddr_t hpa, size_t len, unsigned prot)
{
    return npt_map(vm->ncr3, gpa, hpa, len, prot);
}

static void leave_guest(void *arg)
{
    (void)arg;
}

/* Every VMRUN flushes the guest's translations, so none is stale once each
 * CPU this VM ran on has left the guest, which an interrupt makes it do.
 * Interrupts enabled, no spinlock held (smp_call_function_single). */
static void leave_all(struct arch_hv_vm *vm)
{
    cpumask_t cpus = __atomic_or_fetch(&vm->ran_on, 0, __ATOMIC_SEQ_CST);   /* after the entries' change */
    for (unsigned cpu = 0; cpu < CONFIG_MAX_CPUS; cpu++)
        if (cpus & CPUMASK_OF(cpu))
            smp_call_function_single(cpu, leave_guest, NULL);
}

static int svm_be_vm_unmap(struct arch_hv_vm *vm, uint64_t gpa, size_t len)
{
    int rc = npt_unmap(vm->ncr3, gpa, len);
    if (rc == 0)
        leave_all(vm);
    return rc;
}

static int svm_be_vm_log(struct arch_hv_vm *vm, uint64_t gpa, unsigned op)
{
    if (op != HV_LOG_FLUSH)
        return nested_log(vm->ncr3, gpa, op);
    leave_all(vm);
    return 0;
}

/* Stage 1 gives an x86 guest no interrupt controller of its own, so a
 * device has no line to raise in it. */
static int svm_be_vm_spi(struct arch_hv_vm *vm, unsigned intid)
{
    (void)vm;
    (void)intid;
    return -ENOTSUP;
}

static bool svm_be_vm_query(struct arch_hv_vm *vm, uint64_t gpa, paddr_t *hpa)
{
    return npt_query(vm->ncr3, gpa, hpa);
}

/* --- vCPU: the VMCB --- */

static void seg_set(struct svm_seg *s, uint16_t sel, uint16_t attrib, uint32_t limit, uint64_t base)
{
    s->selector = sel;
    s->attrib = attrib;
    s->limit = limit;
    s->base = base;
}

static void vmcb_reset(struct arch_hv_vcpu *v)
{
    struct vmcb *b = v->vmcb;
    memset(b, 0, sizeof(*b));
    struct vmcb_control *c = &b->control;
    c->intercept_exceptions = hv_x86_seen_exceptions();
    c->intercept_misc1 = SVM_INTERCEPT_INTR | SVM_INTERCEPT_NMI | SVM_INTERCEPT_SMI | SVM_INTERCEPT_INIT |
                         SVM_INTERCEPT_CPUID | SVM_INTERCEPT_INVD | SVM_INTERCEPT_HLT | SVM_INTERCEPT_INVLPGA |
                         SVM_INTERCEPT_RDPMC |
                         SVM_INTERCEPT_IOIO | SVM_INTERCEPT_MSR | SVM_INTERCEPT_SHUTDOWN;
    c->intercept_misc2 = SVM_INTERCEPT_VMRUN | SVM_INTERCEPT_VMMCALL | SVM_INTERCEPT_VMLOAD | SVM_INTERCEPT_VMSAVE |
                         SVM_INTERCEPT_STGI | SVM_INTERCEPT_CLGI | SVM_INTERCEPT_SKINIT | SVM_INTERCEPT_MONITOR |
                         SVM_INTERCEPT_MWAIT | SVM_INTERCEPT_MWAIT_ARM | SVM_INTERCEPT_XSETBV;
    c->iopm_base_pa = g_iopm_pa;
    c->msrpm_base_pa = g_msrpm_pa;
    c->asid = v->vm->asid;
    c->tlb_control = SVM_TLB_FLUSH_ALL;
    c->np_enable = 1;
    c->n_cr3 = v->vm->ncr3;

    struct vmcb_save *s = &b->save;
    seg_set(&s->cs, 0, SVM_ATTR_CODE_RM, 0xFFFF, 0);
    seg_set(&s->ds, 0, SVM_ATTR_DATA_RM, 0xFFFF, 0);
    seg_set(&s->es, 0, SVM_ATTR_DATA_RM, 0xFFFF, 0);
    seg_set(&s->fs, 0, SVM_ATTR_DATA_RM, 0xFFFF, 0);
    seg_set(&s->gs, 0, SVM_ATTR_DATA_RM, 0xFFFF, 0);
    seg_set(&s->ss, 0, SVM_ATTR_DATA_RM, 0xFFFF, 0);
    seg_set(&s->gdtr, 0, 0, 0xFFFF, 0);
    seg_set(&s->idtr, 0, 0, 0xFFFF, 0);
    seg_set(&s->ldtr, 0, SVM_ATTR_LDT, 0xFFFF, 0);
    seg_set(&s->tr, 0, SVM_ATTR_TSS_BUSY, 0xFFFF, 0);
    s->cr0 = CR0_ET | CR0_NW | CR0_CD;
    s->efer = EFER_SVME;
    s->rflags = 0x2;
    s->rip = 0;
    s->dr6 = 0xFFFF0FF0ull;
    s->dr7 = 0x400;
    s->g_pat = PAT_DEFAULT;
    memset(&v->gprs, 0, sizeof(v->gprs));
    v->offered = -1;
    /* Reset: x87 and SSE state components enabled (the architectural
     * XCR0 reset value is 1; the SSE bit is what a real-mode guest gets
     * once it sets CR4.OSFXSR), registers at their reset values. */
    v->guest_xcr0 = XCR0_X87 | XCR0_SSE;
    memcpy(v->fpu, x86_fpu_reset_image(), x86_fpu_info()->area_size);
}

static int svm_be_vcpu_create(struct arch_hv_vm *vm, unsigned index, struct arch_hv_vcpu **out)
{
    (void)index;   /* an x86 vCPU's identity is its APIC id, which the owner sets */
    if (!g_caps.present)
        return -ENOTSUP;
    struct arch_hv_vcpu *v = kzalloc(sizeof(*v));
    if (v == NULL)
        return -ENOMEM;
    v->fpu_raw = kmalloc(x86_fpu_info()->area_size + 64, 0);
    struct page *pg = pmm_alloc_page(PMM_FLAGS_ZERO);
    if (v->fpu_raw == NULL || pg == NULL) {
        if (pg)
            pmm_free_page(pg);
        kfree(v->fpu_raw);
        kfree(v);
        return -ENOMEM;
    }
    v->fpu = (uint8_t *)(((uintptr_t)v->fpu_raw + 63) & ~(uintptr_t)63);
    v->vmcb_pa = page_to_phys(pg);
    v->vmcb = phys_to_virt(v->vmcb_pa);
    v->vm = vm;
    vmcb_reset(v);
    *out = v;
    return 0;
}

static void svm_be_vcpu_destroy(struct arch_hv_vcpu *v)
{
    if (v == NULL)
        return;
    pmm_free_page(phys_to_page(v->vmcb_pa));
    kfree(v->fpu_raw);
    kfree(v);
}

static bool svm_be_vcpu_xstate_enabled(struct arch_hv_vcpu *v)
{
    return (v->vmcb->save.cr4 & CR4_OSXSAVE_) != 0;
}

/* XSETBV is intercepted because XCR0 is not part of the VMCB: the guest's
 * value is kept here and installed around VMRUN. Accept exactly what the
 * hardware would for the components the host enables; anything else is
 * #GP(0), as on a CPU without them. */
static void emulate_xsetbv(struct arch_hv_vcpu *v)
{
    const struct x86_fpu_info *fi = x86_fpu_info();
    struct vmcb *b = v->vmcb;
    if (!fi->xsave || !(b->save.cr4 & CR4_OSXSAVE_)) {
        svm_be_vcpu_inject_exception(v, 6, false, 0);              /* #UD: no XSAVE for this guest */
        return;
    }
    uint64_t value = (v->gprs.rdx << 32) | (b->save.rax & 0xFFFFFFFFull);
    if (b->save.cpl != 0 || (uint32_t)v->gprs.rcx != 0 || !hv_xcr0_valid(value)) {
        svm_be_vcpu_inject_exception(v, 13, true, 0);              /* #GP(0) */
        return;
    }
    v->guest_xcr0 = value;
    skip_instruction(v, b->save.rip + 3);                           /* 0F 01 D1 */
}

static void seg_out(struct cosmo_vcpu_seg *o, const struct svm_seg *s)
{
    o->selector = s->selector;
    o->attrib = hv_seg_from_svm(s->attrib, s->selector);
    o->limit = s->limit;
    o->base = s->base;
}

static void seg_in(struct svm_seg *s, const struct cosmo_vcpu_seg *i)
{
    s->selector = i->selector;
    s->attrib = hv_seg_to_svm(i->attrib);
    s->limit = i->limit;
    s->base = i->base;
}

static void svm_be_vcpu_get_state(struct arch_hv_vcpu *v, struct cosmo_vcpu_regs *o)
{
    const struct vmcb_save *s = &v->vmcb->save;
    const struct svm_gprs *g = &v->gprs;
    memset(o, 0, sizeof(*o));
    o->rax = s->rax; o->rbx = g->rbx; o->rcx = g->rcx; o->rdx = g->rdx;
    o->rsi = g->rsi; o->rdi = g->rdi; o->rbp = g->rbp; o->rsp = s->rsp;
    o->r8 = g->r8; o->r9 = g->r9; o->r10 = g->r10; o->r11 = g->r11;
    o->r12 = g->r12; o->r13 = g->r13; o->r14 = g->r14; o->r15 = g->r15;
    o->rip = s->rip;
    o->rflags = s->rflags;
    seg_out(&o->cs, &s->cs); seg_out(&o->ds, &s->ds); seg_out(&o->es, &s->es);
    seg_out(&o->fs, &s->fs); seg_out(&o->gs, &s->gs); seg_out(&o->ss, &s->ss);
    /* SS.DPL is the CPL, as VMX has it: SYSRET changes the one and not the other. */
    o->ss.attrib = (uint16_t)((o->ss.attrib & ~COSMO_SEG_DPL) | (s->cpl << COSMO_SEG_DPL_SHIFT));
    seg_out(&o->ldtr, &s->ldtr); seg_out(&o->tr, &s->tr);
    seg_out(&o->gdtr, &s->gdtr); seg_out(&o->idtr, &s->idtr);
    o->cr0 = s->cr0; o->cr2 = s->cr2; o->cr3 = s->cr3; o->cr4 = s->cr4;
    o->cr8 = v->vmcb->control.v_tpr & 0xF;
    o->efer = v->vmcb->save.efer & ~EFER_SVME;   /* the CPU's: LMA set when the guest turned paging on */
    o->dr6 = s->dr6; o->dr7 = s->dr7;
    o->pending_irq = ~0ull;
}

static int svm_be_vcpu_set_state(struct arch_hv_vcpu *v, const struct cosmo_vcpu_regs *i)
{
    if (!hv_x86_regs_valid(i, EFER_KNOWN & ~(uint64_t)EFER_SVME, 0))   /* the guest may not become a hypervisor */
        return -EINVAL;
    struct vmcb_save *s = &v->vmcb->save;
    struct svm_gprs *g = &v->gprs;
    s->rax = i->rax; g->rbx = i->rbx; g->rcx = i->rcx; g->rdx = i->rdx;
    g->rsi = i->rsi; g->rdi = i->rdi; g->rbp = i->rbp; s->rsp = i->rsp;
    g->r8 = i->r8; g->r9 = i->r9; g->r10 = i->r10; g->r11 = i->r11;
    g->r12 = i->r12; g->r13 = i->r13; g->r14 = i->r14; g->r15 = i->r15;
    s->rip = i->rip;
    s->rflags = (i->rflags | 0x2) & ~(uint64_t)(1ull << 3 | 1ull << 5 | 1ull << 15);   /* fixed bits */
    seg_in(&s->cs, &i->cs); seg_in(&s->ds, &i->ds); seg_in(&s->es, &i->es);
    seg_in(&s->fs, &i->fs); seg_in(&s->gs, &i->gs); seg_in(&s->ss, &i->ss);
    seg_in(&s->ldtr, &i->ldtr); seg_in(&s->tr, &i->tr);
    seg_in(&s->gdtr, &i->gdtr); seg_in(&s->idtr, &i->idtr);
    s->cr0 = i->cr0; s->cr2 = i->cr2; s->cr3 = i->cr3; s->cr4 = i->cr4;
    v->vmcb->control.v_tpr = (uint8_t)(i->cr8 & 0xF);
    s->dr6 = i->dr6; s->dr7 = i->dr7;
    s->cpl = (i->cr0 & CR0_PE) ? (uint8_t)((i->ss.attrib & COSMO_SEG_DPL) >> COSMO_SEG_DPL_SHIFT) : 0;
    uint64_t efer = i->efer & ~EFER_SVME & ~EFER_LMA;
    if ((efer & EFER_LME) && (i->cr0 & CR0_PG))
        efer |= EFER_LMA;
    s->efer = efer | EFER_SVME;
    return 0;
}

static uint64_t svm_be_vcpu_guest_efer(struct arch_hv_vcpu *v)
{
    return v->vmcb->save.efer & ~EFER_SVME;
}

static int svm_be_vcpu_set_guest_efer(struct arch_hv_vcpu *v, uint64_t efer)
{
    if (efer & ~EFER_KNOWN)
        return -EINVAL;
    if (efer & EFER_SVME)
        return -EINVAL;   /* the guest may not become a hypervisor */
    efer &= ~EFER_LMA;
    if ((efer & EFER_LME) && (v->vmcb->save.cr0 & CR0_PG))
        efer |= EFER_LMA;
    v->vmcb->save.efer = efer | EFER_SVME;
    return 0;
}

static int svm_be_vcpu_msr(struct arch_hv_vcpu *v, uint32_t index, bool write, uint64_t *value)
{
    struct vmcb_save *s = &v->vmcb->save;
    uint64_t *slot;
    switch (index) {
    case MSR_STAR: slot = &s->star; break;
    case MSR_LSTAR: slot = &s->lstar; break;
    case MSR_CSTAR: slot = &s->cstar; break;
    case MSR_SFMASK: slot = &s->sfmask; break;
    case MSR_FS_BASE_: slot = &s->fs.base; break;
    case MSR_GS_BASE_: slot = &s->gs.base; break;
    case MSR_KERNEL_GS_BASE: slot = &s->kernel_gs_base; break;
    case MSR_SYSENTER_CS: slot = &s->sysenter_cs; break;
    case MSR_SYSENTER_ESP: slot = &s->sysenter_esp; break;
    case MSR_SYSENTER_EIP: slot = &s->sysenter_eip; break;
    case MSR_PAT: slot = &s->g_pat; break;
    default: return -ENOENT;
    }
    if (write)
        *slot = *value;
    else
        *value = *slot;
    return 0;
}

/* GPR index in the x86 encoding order (rax rcx rdx rbx rsp rbp rsi rdi r8..r15). */
static uint64_t *gpr_slot(struct arch_hv_vcpu *v, unsigned index)
{
    struct svm_gprs *g = &v->gprs;
    switch (index & 15) {
    case 0: return &v->vmcb->save.rax;
    case 1: return &g->rcx;
    case 2: return &g->rdx;
    case 3: return &g->rbx;
    case 4: return &v->vmcb->save.rsp;
    case 5: return &g->rbp;
    case 6: return &g->rsi;
    case 7: return &g->rdi;
    case 8: return &g->r8;
    case 9: return &g->r9;
    case 10: return &g->r10;
    case 11: return &g->r11;
    case 12: return &g->r12;
    case 13: return &g->r13;
    case 14: return &g->r14;
    default: return &g->r15;
    }
}

static uint64_t svm_be_vcpu_read_gpr(struct arch_hv_vcpu *v, unsigned index)
{
    return *gpr_slot(v, index);
}

static void svm_be_vcpu_write_gpr(struct arch_hv_vcpu *v, unsigned index, uint64_t value)
{
    *gpr_slot(v, index) = value;
}

/* Completing an intercepted instruction on the guest's behalf also ends
 * an STI/MOV-SS interrupt shadow that was active when it was intercepted;
 * left in place, the shadow would inhibit the first instruction after
 * every re-entry and a pending interrupt would never be delivered. */
static void skip_instruction(struct arch_hv_vcpu *v, uint64_t next_rip)
{
    v->vmcb->save.rip = next_rip;
    v->vmcb->control.interrupt_shadow = 0;
}

static void svm_be_vcpu_advance_rip(struct arch_hv_vcpu *v, unsigned bytes)
{
    skip_instruction(v, v->vmcb->save.rip + bytes);
}

static void svm_be_vcpu_set_rip(struct arch_hv_vcpu *v, uint64_t rip)
{
    skip_instruction(v, rip);
}

static uint64_t svm_be_vcpu_rip(struct arch_hv_vcpu *v)
{
    return v->vmcb->save.rip;
}

static void svm_be_vcpu_write_rax(struct arch_hv_vcpu *v, uint64_t value, unsigned size)
{
    uint64_t *rax = &v->vmcb->save.rax;
    switch (size) {
    case 1: *rax = (*rax & ~0xFFull) | (value & 0xFF); break;
    case 2: *rax = (*rax & ~0xFFFFull) | (value & 0xFFFF); break;
    default: *rax = value & 0xFFFFFFFFull; break;   /* 32-bit IN zero-extends */
    }
}

static void svm_be_vcpu_set_irq(struct arch_hv_vcpu *v, int vector)
{
    struct vmcb_control *c = &v->vmcb->control;
    if (vector < 0) {
        c->v_irq = 0;
        c->v_intr_vector = 0;
    } else {
        c->v_irq = 1;
        c->v_intr_vector = (uint8_t)vector;
        c->v_intr_prio = 0x1F;
    }
    v->offered = vector;
}

/* An x86 interrupt is injected at entry and is either taken then or not:
 * nothing holds it across a run, so the answer is always the vector this
 * entry offered. */
static int svm_be_vcpu_irq_delivered(struct arch_hv_vcpu *v)
{
    bool taken = v->offered >= 0 && (v->vmcb->control.v_irq & 1) == 0;
    return taken ? v->offered : -1;
}

static void svm_be_vcpu_inject_exception(struct arch_hv_vcpu *v, uint8_t vector, bool has_error, uint32_t error)
{
    uint64_t e = vector | (vector == 2 ? SVM_EVTINJ_TYPE_NMI : SVM_EVTINJ_TYPE_EXCP) | SVM_EVTINJ_VALID;
    /* A real-mode guest's exceptions push no error code (APM 15.20: EV with
     * CR0.PE clear is not delivered as one), as on VMX. */
    if ((v->vmcb->save.cr0 & CR0_PE) == 0)
        has_error = false;
    if (has_error)
        e |= SVM_EVTINJ_EV | ((uint64_t)error << 32);
    v->vmcb->control.eventinj = e;
}

/* --- run and decode --- */

/* The generic layer's stop handshake (kernel/hvkick.h); NULL leaves this
 * backend running exactly as it did before the kick existed. */
static void svm_be_vcpu_set_kick(struct arch_hv_vcpu *v, struct hv_kick *k)
{
    v->kick = k;
}

static int svm_be_vcpu_run(struct arch_hv_vcpu *v, struct hv_exit *out)
{
    struct vmcb *b = v->vmcb;
    const struct x86_fpu_info *fi = x86_fpu_info();
    arch_irq_state_t s = arch_irq_save();
    struct svm_cpu *c = enable_this_cpu();
    if (c == NULL) {
        arch_irq_restore(s);
        return -ENOMEM;
    }
    __atomic_or_fetch(&v->vm->ran_on, CPUMASK_OF(this_cpu()->cpu_id), __ATOMIC_SEQ_CST);
    /* Guest rule (arch/fpu.h): the owner thread's x87/SSE/AVX registers
     * are saved, the guest's loaded, and the guest runs under its own
     * XCR0; afterwards the guest's registers are captured and the owner's
     * put back. A kernel-thread owner holds no state and gets the reset
     * image, so no guest register stays live in the kernel. Interrupts are
     * off from here to the restore: nothing can switch threads in between. */
    /* The stop handshake, immediately around the entry and inside IRQs-off
     * (kernel/hvkick.h): an IPI after the publication stays pending and the
     * VMCB's interrupt intercept turns it into an exit after VMRUN. */
    if (v->kick) {
        hv_kick_entering(v->kick, (unsigned)this_cpu()->cpu_id);
        if (hv_kick_stopped(v->kick)) {
            hv_kick_left(v->kick);
            arch_irq_restore(s);
            out->kind = HV_EXIT_STOPPED;
            return 0;
        }
    }
    b->control.v_intr_prio = 0x1F;     /* V_IGN_TPR | priority 15 */
    b->control.v_intr_masking = 1;     /* host IF (set at VMRUN) governs physical interrupts; each time: a refused VMRUN clears it */
    bool owner = x86_fpu_save_current();
    x86_fpu_area_restore(v->fpu);
    if (fi->xsave)
        xsetbv(0, v->guest_xcr0);
    x86_spec_guest(this_cpu()->cpu_id, v->vmcb_pa); svm_run(v->vmcb_pa, c->host_vmcb_pa, &v->gprs);
    if (fi->xsave)
        xsetbv(0, fi->xcr0);
    x86_fpu_area_save(v->fpu);
    if (!owner || !x86_fpu_restore_current())
        x86_fpu_area_restore(x86_fpu_reset_image());
    if (v->kick)
        hv_kick_left(v->kick);
    arch_irq_restore(s);

    /* An event that was being delivered when the exit happened (APM 15.7.2)
     * was not delivered. The vector this entry offered stays requested: V_IRQ
     * set again reads as not taken, so the next entry offers it again, as VMX
     * does (VIRT-13). Anything else is injected again. QEMU's SVM records a
     * cut-short interrupt as an exception (type 3) and leaves V_IRQ set, and
     * its VMRUN refuses an exception above 31: a vector of 32 or more is an
     * interrupt whatever its type says. An INT, INT3 or INTO is not injected:
     * RIP is still at it, so it runs again, and an injection would push that
     * RIP for the one after it. */
    uint64_t cut = b->control.exitintinfo;
    if (cut & SVM_EVTINJ_VALID) {
        uint64_t type = cut & (7ull << 8);
        bool software = type == SVM_EVTINJ_TYPE_SOFT ||
                        (type == SVM_EVTINJ_TYPE_EXCP && ((cut & 0xFF) == 3 || (cut & 0xFF) == 4));
        bool irq = type == SVM_EVTINJ_TYPE_INTR || (type == SVM_EVTINJ_TYPE_EXCP && (cut & 0xFF) >= 32);
        if (irq && v->offered >= 0 && (cut & 0xFF) == (uint64_t)v->offered)
            b->control.v_irq |= 1;
        else if (irq)
            b->control.eventinj = (cut & 0xFF) | SVM_EVTINJ_TYPE_INTR | SVM_EVTINJ_VALID;
        else if (!software)
            b->control.eventinj = cut;
    }

    uint64_t code = b->control.exitcode;
    memset(out, 0, sizeof(*out));
    switch (code) {
    case SVM_EXIT_INTR:
    case SVM_EXIT_NMI:
    case SVM_EXIT_SMI:
    case SVM_EXIT_INIT:
        out->kind = HV_EXIT_INTR;
        return 0;
    case SVM_EXIT_EXCP_BASE + 1:    /* #DB: DR6 and DR7 are as its handler finds them (APM 15.12.2) */
    case SVM_EXIT_EXCP_BASE + 17:   /* #AC, whose error code is 0 */
        svm_be_vcpu_inject_exception(v, (uint8_t)(code - SVM_EXIT_EXCP_BASE), code == SVM_EXIT_EXCP_BASE + 17, 0);
        b->control.interrupt_shadow = 0;   /* a delivery ends it */
        out->kind = HV_EXIT_INTR;
        return 0;
    case SVM_EXIT_HLT:
        svm_be_vcpu_advance_rip(v, 1);
        out->kind = HV_EXIT_HLT;
        return 0;
    case SVM_EXIT_CPUID:
        out->kind = HV_EXIT_CPUID;
        return 0;
    case SVM_EXIT_RDPMC:
        /* No PMU is offered to a guest (no CPUID leaf 0xA): #GP(0), as on
         * VMX, rather than the host's own counters. */
        svm_be_vcpu_inject_exception(v, 13, true, 0);
        out->kind = HV_EXIT_INTR;
        return 0;
    case SVM_EXIT_INVD:
        svm_be_vcpu_advance_rip(v, 2);                 /* treated as a no-op (caches are coherent for the guest) */
        out->kind = HV_EXIT_INTR;
        return 0;
    case SVM_EXIT_IOIO: {
        struct svm_ioio io = svm_decode_ioio(b->control.exitinfo1);
        out->kind = HV_EXIT_IO;
        out->io.port = io.port;
        out->io.size = io.size;
        out->io.write = !io.in;
        out->io.string = io.string;
        out->io.rep = io.rep;
        uint64_t info = b->control.exitinfo1;
        out->io.addr_bytes = (info & SVM_IOIO_A64) ? 8 : (info & SVM_IOIO_A32) ? 4 : (info & SVM_IOIO_A16) ? 2 : 0;
        out->io.seg = g_decode_assists ? (uint8_t)((info >> SVM_IOIO_SEG_SHIFT) & 7u) : 0xFF;
        out->io.next_rip = b->control.exitinfo2;   /* architectural for IOIO, NRIP or not */
        return 0;
    }
    case SVM_EXIT_MSR:
        out->kind = HV_EXIT_MSR;
        out->msr.index = (uint32_t)v->gprs.rcx;
        out->msr.write = (b->control.exitinfo1 & 1) != 0;
        return 0;
    case SVM_EXIT_VMMCALL:
        svm_be_vcpu_advance_rip(v, 3);
        out->kind = HV_EXIT_HYPERCALL;
        return 0;
    case SVM_EXIT_NPF:
        out->kind = HV_EXIT_MMIO;
        out->mmio.gpa = b->control.exitinfo2;
        out->mmio.write = (b->control.exitinfo1 & SVM_NPF_WRITE) != 0;
        out->mmio.size = 0;   /* the run loop decodes the instruction (mmiodec.cee) */
        return 0;
    case SVM_EXIT_SHUTDOWN:
        out->kind = HV_EXIT_SHUTDOWN;
        return 0;
    case SVM_EXIT_XSETBV:
        emulate_xsetbv(v);
        out->kind = HV_EXIT_INTR;
        return 0;
    case SVM_EXIT_VMRUN:
    case SVM_EXIT_VMLOAD:
    case SVM_EXIT_VMSAVE:
    case SVM_EXIT_STGI:
    case SVM_EXIT_CLGI:
    case SVM_EXIT_SKINIT:
    case SVM_EXIT_INVLPGA:
    case SVM_EXIT_MONITOR:
    case SVM_EXIT_MWAIT:
    case SVM_EXIT_MWAIT_COND:
        /* The guest is not a hypervisor and has no MONITOR: #UD, like a CPU without them. */
        svm_be_vcpu_inject_exception(v, 6, false, 0);
        out->kind = HV_EXIT_INTR;
        return 0;
    default:
        out->kind = HV_EXIT_FAIL;
        out->fail.code = code;
        out->fail.info1 = b->control.exitinfo1;
        out->fail.info2 = b->control.exitinfo2;
        if (v->unknown_exits++ == 0)
            kwarn("svm: asid %u: exit code 0x%llx info1 0x%llx info2 0x%llx rip 0x%llx", v->vm->asid,
                  (unsigned long long)code, (unsigned long long)b->control.exitinfo1,
                  (unsigned long long)b->control.exitinfo2, (unsigned long long)b->save.rip);
        return 0;
    }
}

/* The backend table (x86/hvops.h): kernel/arch/x86_64/hv.c forwards to
 * whichever backend the CPU turned out to have. */
/* DR0-DR3 have no place in the VMCB and are not kept (backlog VIRT-19). */
static void svm_be_vcpu_parts(struct arch_hv_vcpu *v, struct hv_vcpu_parts *o)
{
    struct vmcb_control *c = &v->vmcb->control;
    uint32_t *event = (uint32_t *)&c->eventinj;   /* the error code is its upper half */
    *o = (struct hv_vcpu_parts){ .xcr0 = &v->guest_xcr0, .fpu = v->fpu, .fpu_size = x86_fpu_info()->area_size,
                                 .event = event, .event_error = event + 1, .shadow = &c->interrupt_shadow,
                                 .tsc_offset = &c->tsc_offset };
}

const struct hv_backend svm_backend = {
    .vcpu_parts = svm_be_vcpu_parts,
    .probe = svm_be_probe,
    .vm_create = svm_be_vm_create,
    .vm_destroy = svm_be_vm_destroy,
    .vm_map = svm_be_vm_map,
    .vm_unmap = svm_be_vm_unmap,
    .vm_query = svm_be_vm_query,
    .vm_log = svm_be_vm_log,
    .vm_raise_spi = svm_be_vm_spi,
    .vm_lower_spi = svm_be_vm_spi,
    .vcpu_create = svm_be_vcpu_create,
    .vcpu_destroy = svm_be_vcpu_destroy,
    .vcpu_get_state = svm_be_vcpu_get_state,
    .vcpu_set_state = svm_be_vcpu_set_state,
    .vcpu_run = svm_be_vcpu_run,
    .vcpu_set_kick = svm_be_vcpu_set_kick,
    .vcpu_set_irq = svm_be_vcpu_set_irq,
    .vcpu_irq_delivered = svm_be_vcpu_irq_delivered,
    .vcpu_timer_deadline = svm_be_vcpu_timer_deadline,
    .vcpu_inject_exception = svm_be_vcpu_inject_exception,
    .vcpu_advance_rip = svm_be_vcpu_advance_rip,
    .vcpu_set_rip = svm_be_vcpu_set_rip,
    .vcpu_rip = svm_be_vcpu_rip,
    .vcpu_guest_efer = svm_be_vcpu_guest_efer,
    .vcpu_set_guest_efer = svm_be_vcpu_set_guest_efer,
    .vcpu_msr = svm_be_vcpu_msr,
    .vcpu_xstate_enabled = svm_be_vcpu_xstate_enabled,
    .vcpu_write_rax = svm_be_vcpu_write_rax,
    .vcpu_read_gpr = svm_be_vcpu_read_gpr,
    .vcpu_write_gpr = svm_be_vcpu_write_gpr,
};
