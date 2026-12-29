/*
 * vmx.c - Intel VT-x backend for arch/hv.h
 * (docs/kernel-services/virtualization/design.md, "The VMX backend").
 *
 * Structured like svm.c so the two read side by side. The differences
 * are the control structure (a VMCS reached only through vmread/vmwrite,
 * so the backend keeps a software shadow of everything generic code can
 * ask for and writes it in at entry), the interrupt model (external
 * interrupts exit rather than SVM's CLGI/STGI window), and the guest's
 * address space (EPT rather than NPT).
 *
 * Neither QEMU's TCG nor an AArch64 development host can execute a VMX
 * instruction, so nothing below runs in this repository's tests: the
 * pure parts are covered by tests/host/test_vmx.c and the rest is
 * compiled, reviewed against the SDM, and inert until the kernel boots
 * on Intel hardware (docs/.../testing.md records this).
 */

#include <kernel/errno.h>
#include <kernel/kmalloc.h>
#include <kernel/log.h>
#include <kernel/page.h>
#include <kernel/percpu.h>
#include <kernel/pmm.h>
#include <kernel/smp.h>
#include <kernel/spinlock.h>
#include <kernel/string.h>

#include <arch/hv.h>
#include <arch/irq.h>

#include <x86/cpu.h>
#include <x86/fpu.h>
#include <arch/hv_backend.h>
#include <x86/hvseg.h>
#include <x86/paging.h>
#include <x86/vmx.h>

#define VMX_VPIDS_MAX 16u

/* Architectural bits and MSR numbers this backend needs; the SVM
 * backend's header has its own copies and is not included here. */
#ifndef CR0_ET
#define CR0_ET (1ull << 4)
#endif
#ifndef CR0_NW
#define CR0_NW (1ull << 29)
#endif
#ifndef CR0_CD
#define CR0_CD (1ull << 30)
#endif
#define CR4_VMXE     (1ull << 13)
#define CR4_OSXSAVE_ (1ull << 18)
#ifndef MSR_EFER
#define MSR_EFER 0xC0000080u
#endif
#define MSR_STAR           0xC0000081u
#define MSR_LSTAR          0xC0000082u
#define MSR_CSTAR          0xC0000083u
#define MSR_SFMASK         0xC0000084u
#define MSR_FS_BASE        0xC0000100u
#define MSR_GS_BASE        0xC0000101u
#define MSR_KERNEL_GS_BASE 0xC0000102u
#define MSR_TSC_AUX        0xC0000103u
#define MSR_SYSENTER_CS    0x174u
#define MSR_SYSENTER_ESP   0x175u
#define MSR_SYSENTER_EIP   0x176u
#define MSR_PAT            0x277u
#define PAT_DEFAULT        0x0007040600070406ull

/* Host descriptors, read where they are needed rather than cached: a
 * VM exit restores them from the VMCS, so they must describe the CPU
 * this vCPU is about to run on. */
static inline uint16_t read_cs(void)
{
    uint16_t v;
    __asm__ volatile("mov %%cs, %0" : "=r"(v));
    return v;
}

static inline uint16_t read_ss(void)
{
    uint16_t v;
    __asm__ volatile("mov %%ss, %0" : "=r"(v));
    return v;
}

static inline uint16_t read_tr(void)
{
    uint16_t v;
    __asm__ volatile("str %0" : "=r"(v));
    return v;
}

struct desc_ptr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

static inline uint64_t gdt_base(void)
{
    struct desc_ptr d;
    __asm__ volatile("sgdt %0" : "=m"(d));
    return d.base;
}

static inline uint64_t idt_base(void)
{
    struct desc_ptr d;
    __asm__ volatile("sidt %0" : "=m"(d));
    return d.base;
}

/* The TSS descriptor is 16 bytes in long mode: base in three pieces. */
static uint64_t tss_base(void)
{
    uint16_t sel = read_tr() & ~7u;
    const uint8_t *e = (const uint8_t *)(uintptr_t)(gdt_base() + sel);
    uint64_t base = (uint64_t)e[2] | ((uint64_t)e[3] << 8) | ((uint64_t)e[4] << 16) | ((uint64_t)e[7] << 24);
    uint32_t high;
    memcpy(&high, e + 8, sizeof(high));
    return base | ((uint64_t)high << 32);
}

/* The guest register file the entry stub loads and the exit stub saves.
 * RSP and RIP are VMCS fields and are not here. The offsets are part of
 * the contract with vmx_run.S. */
struct vmx_gprs {
    uint64_t rax, rbx, rcx, rdx, rsi, rdi, rbp;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15, cr2;   /* CR2 has no VMCS field: the stub carries it */
};

/* Everything generic code may read or write between runs. The VMCS is
 * only reachable while it is the current one on this CPU, so the shadow
 * is the source of truth and is written in at entry. */
struct vmx_state {
    struct cosmo_vcpu_seg cs, ds, es, fs, gs, ss, ldtr, tr, gdtr, idtr;
    uint64_t cr0, cr3, cr4, dr6, dr7, rflags, rip, rsp;
    uint64_t efer, pat, sysenter_cs, sysenter_esp, sysenter_eip;
    uint64_t star, lstar, cstar, sfmask, kernel_gs_base, tsc_aux;
};

struct arch_hv_vm {
    paddr_t eptp_root;
    uint16_t vpid;
    cpumask_t ran_on;      /* CPUs that have entered this VM: where its cached translations can be */
};

struct arch_hv_vcpu {
    struct arch_hv_vm *vm;
    /* The guest's translations changed where a real CPU flushes its TLB
     * (a mode switch through cr_access, an INIT or SIPI through set_state):
     * the next entry flushes the VPID's. */
    bool flush_tlb;
    /* The guest's interruptibility (SDM 25.4.2), read after each exit and
     * written at each entry: a skipped instruction ends it. */
    uint64_t shadow;
    uint64_t tsc_offset;   /* the guest's TSC less the host's */
    uint64_t pdpte[4];     /* a PAE guest's, which the CPU keeps in the VMCS (EPT) */
    /* The guest's DR0-DR3 (MOV-DR exits; DR6 and DR7 are in st): kept, read
     * back and reset, not loaded into the hardware. */
    uint64_t dr[4];
    paddr_t vmcs_pa, vapic_pa;
    void *vmcs;
    uint32_t *vapic;       /* the virtual-APIC page: vlapic.cee's TPR (0x80) and TPR threshold (0xFF0) */
    struct vmx_gprs gprs;
    struct vmx_state st;
    bool launched;         /* VMLAUNCH once, VMRESUME after */
    int loaded_cpu;        /* the CPU whose current VMCS this is, -1 for none */
    struct hv_kick *kick;  /* the owner's stop handshake, or NULL (kernel/hvkick.h) */
    int offered;           /* the vector the manager offered, -1 for none */
    bool irq_taken;
    uint32_t pending_event;   /* VM-entry interruption information, 0 = none */
    uint32_t pending_error, pending_len;   /* its error code; a software event's instruction length */
    uint64_t guest_xcr0;
    unsigned unknown_exits;
    void *fpu, *fpu_raw;
    /* the last exit, cached for the decoder */
    uint32_t exit_reason, exit_intr_info, exit_instr_len, exit_instr_info;
    uint64_t exit_qual, exit_gpa, exit_vm_error;
};

struct vmx_cpu {
    bool enabled;
    paddr_t vmxon_pa;
    /* The vCPU that last entered here, and its VPID: the TLB may hold its
     * translations, tagged with a VPID its VM's other vCPUs share. */
    const struct arch_hv_vcpu *last_vcpu;
    uint16_t last_vpid;
    /* The VMCS VMPTRLD last made current here (0: none). A VMCS stays active
     * on this CPU (loaded_cpu) after another vCPU's VMPTRLD here, but is no
     * longer current, and VMRESUME acts on the current one. */
    paddr_t current_vmcs;
};

static struct hv_caps g_caps = { .present = false, .name = "none" };
static struct vmx_cpu g_cpus[CONFIG_MAX_CPUS];
static paddr_t g_msr_bitmap_pa;
static uint32_t g_revision;
static bool g_true_ctls;
static uint32_t g_pin_ctls, g_cpu_ctls, g_cpu_ctls2, g_exit_ctls, g_entry_ctls;
static uint64_t g_cr0_fixed0, g_cr0_fixed1, g_cr4_fixed0, g_cr4_fixed1;
/* The CR0 bits a guest must have set: FIXED0, less PE and PG with unrestricted
 * guest (SDM 26.3.1.1), which exists to let a guest run with them clear. A
 * CPU (or a nested hypervisor: Hyper-V) whose FIXED0 has PG set would
 * otherwise force paging on a paging-off guest. */
static uint64_t g_guest_cr0_fixed0;
static bool g_ins_outs_info;   /* VMX_BASIC[54]: INS/OUTS exits report their address size and segment */
static uint32_t g_vpid_used = 1;   /* bit i: VPID i taken; 0 is the host's */
static bool g_invept_single;       /* the CPU has single-context INVEPT */
static spinlock_t g_vpid_lock = SPINLOCK_INIT("vmx-vpid");

/* --- VMCS access -------------------------------------------------------- */

static inline uint64_t vmread(uint32_t field)
{
    uint64_t value = 0;
    __asm__ volatile("vmread %1, %0" : "=rm"(value) : "r"((uint64_t)field) : "cc");
    return value;
}

static inline void vmwrite(uint32_t field, uint64_t value)
{
    __asm__ volatile("vmwrite %1, %0" : : "r"((uint64_t)field), "rm"(value) : "cc");
}

static inline bool vmptrld(paddr_t pa)
{
    bool fail;
    __asm__ volatile("vmptrld %1; setna %0" : "=q"(fail) : "m"(pa) : "cc");
    return !fail;
}

static inline void vmclear(paddr_t pa)
{
    __asm__ volatile("vmclear %0" : : "m"(pa) : "cc");
}

/* vmx_run.S: loads the guest GPRs, enters, and saves them on the way
 * out. Returns 0 for an exit, 1 when the entry itself failed. */
extern uint32_t vmx_run(struct vmx_gprs *gprs, uint32_t launched);

/* --- invalidation ------------------------------------------------------- */

/* INVEPT and INVVPID reach only the CPU that executes them, and a VM's
 * translations can be cached on every CPU it has run on, so both are
 * sent there with smp_call_function_single. A guest-physical mapping loses
 * a right only by being removed or by the log of changed pages taking its
 * write bit (vmx_be_vm_log), so this is needed then, and when a VM (with its EPT root and its VPID) is
 * about to be reused by another VM -- exactly the "an address is
 * reusable only once the hardware has stopped translating it" rule the
 * IOMMU layer keeps (docs/kernel/iommu/invariants.md IOM6). */
struct invalidate_ctx {
    uint64_t eptp;
    uint16_t vpid;
};

static inline void invept(uint64_t type, uint64_t eptp)
{
    struct { uint64_t eptp, reserved; } desc = { eptp, 0 };
    __asm__ volatile("invept %1, %0" : : "r"(type), "m"(desc) : "cc", "memory");
}

static inline void invvpid(uint64_t type, uint16_t vpid)
{
    struct { uint64_t vpid_and_pad, gla; } desc = { vpid, 0 };
    __asm__ volatile("invvpid %1, %0" : : "r"(type), "m"(desc) : "cc", "memory");
}

static void invalidate_here(void *arg)
{
    const struct invalidate_ctx *c = arg;
    if (!g_cpus[this_cpu()->cpu_id].enabled)
        return;   /* this CPU never entered VMX operation: nothing is cached */
    if (g_invept_single)
        invept(1 /* single context */, c->eptp);
    else
        invept(2 /* all contexts */, 0);
    if (c->vpid)
        invvpid(2 /* all contexts */, c->vpid);
}

/* Interrupts enabled, no spinlock held (smp_call_function_single). */
static void invalidate_vm(struct arch_hv_vm *vm)
{
    struct invalidate_ctx ctx = { .eptp = vmx_eptp(vm->eptp_root, false), .vpid = vm->vpid };
    cpumask_t cpus = __atomic_or_fetch(&vm->ran_on, 0, __ATOMIC_SEQ_CST);   /* after the entries' change, a full barrier */
    for (unsigned cpu = 0; cpu < CONFIG_MAX_CPUS; cpu++)
        if (cpus & CPUMASK_OF(cpu))
            smp_call_function_single(cpu, invalidate_here, &ctx);
}

/* --- setup helpers ------------------------------------------------------ */

static paddr_t alloc_page_filled(int fill)
{
    struct page *pg = pmm_alloc_page(0);
    if (pg == NULL)
        return 0;
    memset(page_to_virt(pg), fill, PAGE_SIZE);
    return page_to_phys(pg);
}

static int vpid_alloc(uint16_t *out)
{
    arch_irq_state_t s = spin_lock_irqsave(&g_vpid_lock);
    for (unsigned i = 1; i < VMX_VPIDS_MAX; i++) {
        if (!(g_vpid_used & (1u << i))) {
            g_vpid_used |= 1u << i;
            spin_unlock_irqrestore(&g_vpid_lock, s);
            *out = (uint16_t)i;
            return 0;
        }
    }
    spin_unlock_irqrestore(&g_vpid_lock, s);
    return -EBUSY;
}

static void vpid_free(uint16_t vpid)
{
    arch_irq_state_t s = spin_lock_irqsave(&g_vpid_lock);
    g_vpid_used &= ~(1u << vpid);
    spin_unlock_irqrestore(&g_vpid_lock, s);
}

static int vmx_be_probe(struct hv_caps *out)
{
    struct cpuid_regs r;
    cpuid(1, 0, &r);
    if (!(r.ecx & (1u << 5))) {   /* CPUID.1:ECX.VMX */
        *out = g_caps;
        return -ENOTSUP;
    }
    uint64_t fc = rdmsr(MSR_IA32_FEATURE_CONTROL);
    if (fc & FEATURE_CONTROL_LOCK) {
        if (!(fc & FEATURE_CONTROL_VMXON)) {
            kwarn("vmx: disabled by firmware (IA32_FEATURE_CONTROL locked without VMXON)");
            *out = g_caps;
            return -ENOTSUP;
        }
    } else {
        wrmsr(MSR_IA32_FEATURE_CONTROL, fc | FEATURE_CONTROL_LOCK | FEATURE_CONTROL_VMXON);
    }

    uint64_t basic = rdmsr(MSR_IA32_VMX_BASIC);
    g_ins_outs_info = (basic & (1ull << 54)) != 0;   /* the instruction information of INS/OUTS */
    g_revision = VMX_BASIC_REVISION(basic);
    g_true_ctls = (basic & VMX_BASIC_TRUE_CTLS) != 0;
    if (VMX_BASIC_SIZE(basic) > PAGE_SIZE || VMX_BASIC_MEMTYPE(basic) != 6) {
        kwarn("vmx: unusable VMCS (size %u, memory type %u)", VMX_BASIC_SIZE(basic), VMX_BASIC_MEMTYPE(basic));
        *out = g_caps;
        return -ENOTSUP;
    }

    uint64_t pin_cap = rdmsr(g_true_ctls ? MSR_IA32_VMX_TRUE_PINBASED : MSR_IA32_VMX_PINBASED_CTLS);
    uint64_t cpu_cap = rdmsr(g_true_ctls ? MSR_IA32_VMX_TRUE_PROCBASED : MSR_IA32_VMX_PROCBASED_CTLS);
    uint64_t exit_cap = rdmsr(g_true_ctls ? MSR_IA32_VMX_TRUE_EXIT : MSR_IA32_VMX_EXIT_CTLS);
    uint64_t entry_cap = rdmsr(g_true_ctls ? MSR_IA32_VMX_TRUE_ENTRY : MSR_IA32_VMX_ENTRY_CTLS);

    /* What the design requires of the CPU; anything missing means the
     * backend is not used, as SVM refuses a CPU without nested paging. */
    uint32_t pin_want = PIN_EXT_INTR_EXITING | PIN_NMI_EXITING | PIN_VIRTUAL_NMIS;   /* the guest's IRET unblocks its own */
    uint32_t cpu_want = CPU_HLT_EXITING | CPU_UNCOND_IO_EXITING | CPU_USE_MSR_BITMAPS | CPU_SECONDARY_CTLS |
                        CPU_MWAIT_EXITING | CPU_MONITOR_EXITING | CPU_RDPMC_EXITING | CPU_MOV_DR_EXITING | (3u << 19);
    /* 19, 20: CR8 load and store exit (unshadowed, CR8 is the host's TPR). No INVLPG exiting: EPT's guest owns it. */
    /* No EXIT_CTL_ACK_INTR: an external interrupt that ends the guest's run
     * stays pending in the LAPIC and is taken by the host's own handler when
     * the run loop re-enables interrupts, as on SVM. Acknowledged on exit, its
     * vector would be consumed with nothing to dispatch it or send its EOI,
     * and the host's tick would stop for good after the first (C1, the first
     * execution under Hyper-V: hv-guest-spin never ended). */
    uint32_t exit_want = EXIT_CTL_HOST_ADDR_SPACE | EXIT_CTL_SAVE_EFER | EXIT_CTL_LOAD_EFER | EXIT_CTL_SAVE_PAT |
                         EXIT_CTL_LOAD_PAT;
    uint32_t entry_want = ENTRY_CTL_LOAD_EFER | ENTRY_CTL_LOAD_PAT;
    if (!vmx_ctls_ok(pin_cap, pin_want) || !vmx_ctls_ok(cpu_cap, cpu_want) || !vmx_ctls_ok(exit_cap, exit_want) ||
        !vmx_ctls_ok(entry_cap, entry_want)) {
        kwarn("vmx: the CPU lacks a required execution control; not used");
        *out = g_caps;
        return -ENOTSUP;
    }

    uint64_t cpu2_cap = rdmsr(MSR_IA32_VMX_PROCBASED_CTLS2);
    /* No descriptor-table exiting: a guest's LGDT, LIDT, LLDT and LTR are its own, as on SVM. */
    uint32_t cpu2_want = CPU2_ENABLE_EPT | CPU2_UNRESTRICTED | CPU2_WBINVD_EXITING;
    /* RDTSCP for a guest that CPUID tells it has (leaf 0x80000001 passes
     * the host's bit through); without it RDTSCP is #UD, as SVM never is.
     * Optional: a CPU without it keeps the #UD. */
    if (vmx_ctls_ok(cpu2_cap, CPU2_ENABLE_RDTSCP))
        cpu2_want |= CPU2_ENABLE_RDTSCP;
    /* INVPCID likewise: CPUID 7 passes the host's bit, and Linux uses it
     * to flush its TLB; disabled, it is #UD in early boot, where nothing
     * reports it. */
    if (vmx_ctls_ok(cpu2_cap, CPU2_ENABLE_INVPCID))
        cpu2_want |= CPU2_ENABLE_INVPCID;
    uint64_t ept_cap = rdmsr(MSR_IA32_VMX_EPT_VPID_CAP);
    if (!vmx_ctls_ok(cpu2_cap, CPU2_ENABLE_EPT) || !(ept_cap & VMX_EPT_PAGE_WALK_4) ||
        !(ept_cap & VMX_EPT_MEMTYPE_WB)) {
        kwarn("vmx: present without four-level write-back EPT; not used");
        *out = g_caps;
        return -ENOTSUP;
    }
    if (!(ept_cap & VMX_EPT_INVEPT) || !(ept_cap & (VMX_EPT_INVEPT_SINGLE | VMX_EPT_INVEPT_GLOBAL))) {
        /* Without a way to invalidate, an unmapped page or a reused EPT
         * root would keep translating; the backend will not run guests
         * it cannot revoke memory from. */
        kwarn("vmx: EPT without INVEPT; not used");
        *out = g_caps;
        return -ENOTSUP;
    }
    g_invept_single = (ept_cap & VMX_EPT_INVEPT_SINGLE) != 0;
    bool unrestricted = vmx_ctls_ok(cpu2_cap, CPU2_UNRESTRICTED);
    bool vpid = vmx_ctls_ok(cpu2_cap, CPU2_ENABLE_VPID) && (ept_cap & VMX_EPT_INVVPID);
    if (vpid)
        cpu2_want |= CPU2_ENABLE_VPID;
    if (!unrestricted)
        cpu2_want &= ~(uint32_t)CPU2_UNRESTRICTED;

    /* 21: the TPR shadow, where the CPU has it, for 19 and 20: a MOV to or from CR8 (Windows' IRQL) is the virtual-APIC
     * page's TPR (vlapic.cee), with no exit; one below the threshold exits (43). Roadmap 2.0 VM5. */
    if (vmx_ctls_ok(cpu_cap, (cpu_want & ~(3u << 19)) | CPU_USE_TPR_SHADOW))
        cpu_want = (cpu_want & ~(3u << 19)) | CPU_USE_TPR_SHADOW;
    if (vmx_ctls_ok(cpu_cap, CPU_USE_TSC_OFFSET))
        cpu_want |= CPU_USE_TSC_OFFSET;   /* a guest that comes from another host keeps its TSC */
    g_pin_ctls = vmx_fix_ctls(pin_cap, pin_want);
    g_cpu_ctls = vmx_fix_ctls(cpu_cap, cpu_want);
    g_cpu_ctls2 = vmx_fix_ctls(cpu2_cap, cpu2_want);
    g_exit_ctls = vmx_fix_ctls(exit_cap, exit_want);
    g_entry_ctls = vmx_fix_ctls(entry_cap, entry_want);
    g_cr0_fixed0 = rdmsr(MSR_IA32_VMX_CR0_FIXED0);
    g_cr0_fixed1 = rdmsr(MSR_IA32_VMX_CR0_FIXED1);
    g_cr4_fixed0 = rdmsr(MSR_IA32_VMX_CR4_FIXED0);
    g_cr4_fixed1 = rdmsr(MSR_IA32_VMX_CR4_FIXED1);
    g_guest_cr0_fixed0 = g_cr0_fixed0;
    if (g_cpu_ctls2 & CPU2_UNRESTRICTED)
        g_guest_cr0_fixed0 &= ~(uint64_t)(CR0_PE | CR0_PG);

    g_msr_bitmap_pa = alloc_page_filled(0xFF);   /* every MSR exits, as SVM's MSRPM */
    if (g_msr_bitmap_pa == 0)
        return -ENOMEM;

    g_caps.present = true;
    g_caps.name = "vmx";
    g_caps.max_asids = vpid ? VMX_VPIDS_MAX : 1;
    g_caps.nested_paging = true;
    g_caps.real_mode_guest = unrestricted;   /* without it, only a paged guest can start */
    g_caps.map_prot = true;
    g_caps.large_pages = (ept_cap & VMX_EPT_2MB) != 0;
    g_caps.max_vcpus = 0;
    g_caps.inject_irq = true;        /* event injection at VM entry */
    kinfo("vmx: VT-x with EPT%s%s, revision %u", unrestricted ? ", unrestricted guest" : "",
          vpid ? ", VPID" : "", g_revision);
    *out = g_caps;
    return 0;
}

/* Interrupts disabled. VMXON on this CPU the first time it runs a guest. */
static struct vmx_cpu *enable_this_cpu(void)
{
    struct vmx_cpu *c = &g_cpus[this_cpu()->cpu_id];
    if (c->enabled)
        return c;
    paddr_t region = alloc_page_filled(0);
    if (region == 0)
        return NULL;
    *(uint32_t *)phys_to_virt(region) = g_revision;
    uint64_t cr4 = read_cr4();
    write_cr4(cr4 | CR4_VMXE);
    /* CR0 and CR4 must satisfy the fixed-bit MSRs before VMXON. */
    write_cr0((read_cr0() | g_cr0_fixed0) & g_cr0_fixed1);
    write_cr4((read_cr4() | g_cr4_fixed0) & g_cr4_fixed1);
    bool fail;
    __asm__ volatile("vmxon %1; setna %0" : "=q"(fail) : "m"(region) : "cc");
    if (fail) {
        write_cr4(cr4);
        pmm_free_page(phys_to_page(region));
        kerror("vmx: VMXON refused on CPU %u", this_cpu()->cpu_id);
        return NULL;
    }
    c->vmxon_pa = region;
    c->enabled = true;
    return c;
}

/* --- VM --------------------------------------------------------------- */

static int vmx_be_vm_create(struct arch_hv_vm **out)
{
    if (!g_caps.present)
        return -ENOTSUP;
    struct arch_hv_vm *vm = kzalloc(sizeof(*vm));
    if (vm == NULL)
        return -ENOMEM;
    if (g_cpu_ctls2 & CPU2_ENABLE_VPID) {
        int rc = vpid_alloc(&vm->vpid);
        if (rc) {
            kfree(vm);
            return rc;
        }
    }
    vm->eptp_root = ept_create();
    if (vm->eptp_root == 0) {
        if (vm->vpid)
            vpid_free(vm->vpid);
        kfree(vm);
        return -ENOMEM;
    }
    *out = vm;
    return 0;
}

static void vmx_be_vm_destroy(struct arch_hv_vm *vm)
{
    if (vm == NULL)
        return;
    /* Before the tables are freed and the VPID handed to the next VM:
     * every CPU that ran this one drops what it cached for it. */
    invalidate_vm(vm);
    ept_destroy(vm->eptp_root);
    if (vm->vpid)
        vpid_free(vm->vpid);
    kfree(vm);
}

/* Adding a mapping needs no invalidation: an EPT violation does not
 * leave a cached translation behind, so nothing stale can cover the
 * address. Removing one does (vmx_be_vm_unmap). */
static int vmx_be_vm_map(struct arch_hv_vm *vm, uint64_t gpa, paddr_t hpa, size_t len, unsigned prot)
{
    return ept_map(vm->eptp_root, gpa, hpa, len, prot);
}

static int vmx_be_vm_unmap(struct arch_hv_vm *vm, uint64_t gpa, size_t len)
{
    int rc = ept_unmap(vm->eptp_root, gpa, len);
    if (rc == 0)
        invalidate_vm(vm);   /* the entries are gone; the caches must be too */
    return rc;
}

static int vmx_be_vm_log(struct arch_hv_vm *vm, uint64_t gpa, unsigned op)
{
    if (op != HV_LOG_FLUSH)
        return nested_log(vm->eptp_root, gpa, op);
    invalidate_vm(vm);
    return 0;
}

/* Stage 1 gives an x86 guest no interrupt controller of its own, so a
 * device has no line to raise in it. */
static int vmx_be_vm_spi(struct arch_hv_vm *vm, unsigned intid)
{
    (void)vm;
    (void)intid;
    return -ENOTSUP;
}

static bool vmx_be_vm_query(struct arch_hv_vm *vm, uint64_t gpa, paddr_t *hpa)
{
    return ept_query(vm->eptp_root, gpa, hpa);
}

/* --- vCPU ------------------------------------------------------------- */

static void seg_reset(struct cosmo_vcpu_seg *s, uint16_t attrib, uint32_t limit)
{
    s->selector = 0;
    s->attrib = attrib;
    s->limit = limit;
    s->base = 0;
}

/* The architectural reset state, which only an unrestricted guest can
 * enter directly (caps.real_mode_guest). */
static void vmx_state_reset(struct arch_hv_vcpu *v)
{
    struct vmx_state *s = &v->st;
    memset(s, 0, sizeof(*s));
    const uint16_t code_rm = COSMO_SEG_P | COSMO_SEG_S | 0xB;   /* execute/read, accessed */
    const uint16_t data_rm = COSMO_SEG_P | COSMO_SEG_S | 0x3;   /* read/write, accessed */
    seg_reset(&s->cs, code_rm, 0xFFFF);
    seg_reset(&s->ds, data_rm, 0xFFFF);
    seg_reset(&s->es, data_rm, 0xFFFF);
    seg_reset(&s->fs, data_rm, 0xFFFF);
    seg_reset(&s->gs, data_rm, 0xFFFF);
    seg_reset(&s->ss, data_rm, 0xFFFF);
    seg_reset(&s->ldtr, 0x82, 0xFFFF);        /* LDT, present */
    seg_reset(&s->tr, 0x8B, 0xFFFF);          /* 32-bit TSS, busy */
    seg_reset(&s->gdtr, 0, 0xFFFF);
    seg_reset(&s->idtr, 0, 0xFFFF);
    s->cr0 = CR0_ET | CR0_NW | CR0_CD;
    s->rflags = 0x2;
    s->dr6 = 0xFFFF0FF0ull;
    s->dr7 = 0x400;
    s->pat = PAT_DEFAULT;
    memset(&v->gprs, 0, sizeof(v->gprs));
    v->offered = -1;
    v->launched = false;
    v->loaded_cpu = -1;
    v->guest_xcr0 = XCR0_X87 | XCR0_SSE;
    memcpy(v->fpu, x86_fpu_reset_image(), x86_fpu_info()->area_size);
}

static int vmx_be_vcpu_create(struct arch_hv_vm *vm, unsigned index, struct arch_hv_vcpu **out)
{
    (void)index;   /* an x86 vCPU's identity is its APIC id, which the owner sets */
    if (!g_caps.present)
        return -ENOTSUP;
    struct arch_hv_vcpu *v = kzalloc(sizeof(*v));
    if (v == NULL)
        return -ENOMEM;
    v->fpu_raw = kmalloc(x86_fpu_info()->area_size + 64, 0);
    struct page *pg = pmm_alloc_page(PMM_FLAGS_ZERO), *ap = pmm_alloc_page(PMM_FLAGS_ZERO);
    if (v->fpu_raw == NULL || pg == NULL || ap == NULL) {
        if (pg)
            pmm_free_page(pg);
        if (ap)
            pmm_free_page(ap);
        kfree(v->fpu_raw);
        kfree(v);
        return -ENOMEM;
    }
    v->fpu = (void *)(((uintptr_t)v->fpu_raw + 63) & ~(uintptr_t)63);
    v->vm = vm;
    v->vmcs_pa = page_to_phys(pg);
    v->vmcs = page_to_virt(pg);
    v->vapic_pa = page_to_phys(ap);
    v->vapic = page_to_virt(ap);
    *(uint32_t *)v->vmcs = g_revision;   /* the VMCS revision identifier */
    vmx_state_reset(v);
    *out = v;
    return 0;
}

/* VMCLEAR acts on the processor where the VMCS is active: run anywhere else it leaves
 * that processor's copy, which it writes back into the region later -- into a freed
 * page, once the vCPU is gone (a whole page of VMCS data, pmm's use-after-free, under
 * Hyper-V with hv-guest-smp-pio's vCPUs on CPUs 0 and 1: C1, 2026-12-07). */
static void vmcs_clear_here(void *arg)
{
    struct arch_hv_vcpu *v = arg;
    struct vmx_cpu *c = &g_cpus[this_cpu()->cpu_id];
    vmclear(v->vmcs_pa);
    if (c->current_vmcs == v->vmcs_pa)
        c->current_vmcs = 0;   /* VMCLEAR of the current VMCS leaves none current */
    v->loaded_cpu = -1;
    v->launched = false;
}

/* Interrupts on, no spin lock held (smp_call_function_single), the vCPU not running. */
static void vmcs_clear(struct arch_hv_vcpu *v)
{
    if (v->loaded_cpu >= 0)
        smp_call_function_single((unsigned)v->loaded_cpu, vmcs_clear_here, v);
}

static void vmx_be_vcpu_destroy(struct arch_hv_vcpu *v)
{
    if (v == NULL)
        return;
    vmcs_clear(v);
    pmm_free_page(phys_to_page(v->vmcs_pa));
    pmm_free_page(phys_to_page(v->vapic_pa));
    kfree(v->fpu_raw);
    kfree(v);
}

static void vmx_be_vcpu_get_state(struct arch_hv_vcpu *v, struct cosmo_vcpu_regs *o)
{
    memset(o, 0, sizeof(*o));
    const struct vmx_gprs *g = &v->gprs;
    o->rax = g->rax; o->rbx = g->rbx; o->rcx = g->rcx; o->rdx = g->rdx;
    o->rsi = g->rsi; o->rdi = g->rdi; o->rbp = g->rbp;
    o->r8 = g->r8; o->r9 = g->r9; o->r10 = g->r10; o->r11 = g->r11;
    o->r12 = g->r12; o->r13 = g->r13; o->r14 = g->r14; o->r15 = g->r15;
    o->rsp = v->st.rsp;
    o->rip = v->st.rip;
    o->rflags = v->st.rflags;
    o->cs = v->st.cs; o->ds = v->st.ds; o->es = v->st.es; o->fs = v->st.fs;
    o->gs = v->st.gs; o->ss = v->st.ss; o->ldtr = v->st.ldtr; o->tr = v->st.tr;
    o->gdtr = v->st.gdtr; o->idtr = v->st.idtr;
    o->cr0 = v->st.cr0; o->cr2 = g->cr2; o->cr3 = v->st.cr3; o->cr4 = v->st.cr4;
    o->efer = v->st.efer;
    o->dr6 = v->st.dr6; o->dr7 = v->st.dr7;
    o->pending_irq = v->offered < 0 ? ~0ull : (uint64_t)v->offered;
}

static int vmx_be_vcpu_set_state(struct arch_hv_vcpu *v, const struct cosmo_vcpu_regs *i)
{
    /* CR4.VMXE stays the host's: a guest may not become a hypervisor. */
    if (!hv_x86_regs_valid(i, EFER_SCE | EFER_LME | EFER_LMA | EFER_NXE, CR4_VMXE))
        return -EINVAL;
    struct vmx_gprs *g = &v->gprs;
    g->rax = i->rax; g->rbx = i->rbx; g->rcx = i->rcx; g->rdx = i->rdx;
    g->rsi = i->rsi; g->rdi = i->rdi; g->rbp = i->rbp;
    g->r8 = i->r8; g->r9 = i->r9; g->r10 = i->r10; g->r11 = i->r11;
    g->r12 = i->r12; g->r13 = i->r13; g->r14 = i->r14; g->r15 = i->r15;
    v->st.rsp = i->rsp;
    v->st.rip = i->rip;
    v->st.rflags = i->rflags | 0x2;   /* bit 1 reads as one */
    v->flush_tlb = true;
    v->st.cs = i->cs; v->st.ds = i->ds; v->st.es = i->es; v->st.fs = i->fs;
    v->st.gs = i->gs; v->st.ss = i->ss; v->st.ldtr = i->ldtr; v->st.tr = i->tr;
    v->st.gdtr = i->gdtr; v->st.idtr = i->idtr;
    v->st.cr0 = i->cr0; g->cr2 = i->cr2; v->st.cr3 = i->cr3; v->st.cr4 = i->cr4;
    v->st.efer = i->efer;
    v->st.dr6 = i->dr6; v->st.dr7 = i->dr7;
    return 0;
}

static uint64_t vmx_be_vcpu_guest_efer(struct arch_hv_vcpu *v)
{
    return v->st.efer;
}

static int vmx_be_vcpu_set_guest_efer(struct arch_hv_vcpu *v, uint64_t efer)
{
    if (efer & ~(uint64_t)(EFER_SCE | EFER_LME | EFER_LMA | EFER_NXE))
        return -EINVAL;
    v->st.efer = efer;
    return 0;
}

/* The MSRs this backend keeps for the guest. On VMX these live in VMCS
 * fields, or are swapped into the CPU around each run (vmx_be_vcpu_run),
 * rather than in a save area: why the interface names MSRs. */
static int vmx_be_vcpu_msr(struct arch_hv_vcpu *v, uint32_t index, bool write, uint64_t *value)
{
    uint64_t *slot;
    switch (index) {
    case MSR_STAR: slot = &v->st.star; break;
    case MSR_LSTAR: slot = &v->st.lstar; break;
    case MSR_CSTAR: slot = &v->st.cstar; break;
    case MSR_SFMASK: slot = &v->st.sfmask; break;
    case MSR_KERNEL_GS_BASE: slot = &v->st.kernel_gs_base; break;
    case MSR_TSC_AUX: slot = &v->st.tsc_aux; break;   /* RDTSCP's, with RDTSCP enabled */
    case MSR_FS_BASE: slot = &v->st.fs.base; break;
    case MSR_GS_BASE: slot = &v->st.gs.base; break;
    case MSR_PAT: slot = &v->st.pat; break;
    case MSR_SYSENTER_CS: slot = &v->st.sysenter_cs; break;
    case MSR_SYSENTER_ESP: slot = &v->st.sysenter_esp; break;
    case MSR_SYSENTER_EIP: slot = &v->st.sysenter_eip; break;
    default:
        return -ENOENT;   /* not ours: the generic MSR model decides */
    }
    if (write)
        *slot = *value;
    else
        *value = *slot;
    return 0;
}

static bool vmx_be_vcpu_xstate_enabled(struct arch_hv_vcpu *v)
{
    return (v->st.cr4 & CR4_OSXSAVE_) != 0;
}

/* A guest GPR by its x86 number (rax rcx rdx rbx rsp rbp rsi rdi r8..r15),
 * NULL past r15; rsp lives in the saved state. All sixteen: a decoded MMIO
 * access names r8-r15 as often as the others (VIRT-13). */
static uint64_t *gpr_slot(struct arch_hv_vcpu *v, unsigned index)
{
    struct vmx_gprs *g = &v->gprs;
    switch (index) {
    case HV_GPR_RAX: return &g->rax;
    case HV_GPR_RCX: return &g->rcx;
    case HV_GPR_RDX: return &g->rdx;
    case HV_GPR_RBX: return &g->rbx;
    case HV_GPR_RSP: return &v->st.rsp;
    case HV_GPR_RBP: return &g->rbp;
    case HV_GPR_RSI: return &g->rsi;
    case HV_GPR_RDI: return &g->rdi;
    case 8: return &g->r8;    case 9: return &g->r9;    case 10: return &g->r10;  case 11: return &g->r11;
    case 12: return &g->r12;  case 13: return &g->r13;  case 14: return &g->r14;  case 15: return &g->r15;
    default: return NULL;
    }
}

static uint64_t vmx_be_vcpu_read_gpr(struct arch_hv_vcpu *v, unsigned index)
{
    uint64_t *p = gpr_slot(v, index);
    return p ? *p : 0;
}

static void vmx_be_vcpu_write_gpr(struct arch_hv_vcpu *v, unsigned index, uint64_t value)
{
    uint64_t *p = gpr_slot(v, index);
    if (p)
        *p = value;
}

static void vmx_be_vcpu_write_rax(struct arch_hv_vcpu *v, uint64_t value, unsigned size)
{
    switch (size) {
    case 1: v->gprs.rax = (v->gprs.rax & ~0xFFull) | (value & 0xFF); break;
    case 2: v->gprs.rax = (v->gprs.rax & ~0xFFFFull) | (value & 0xFFFF); break;
    default: v->gprs.rax = value & 0xFFFFFFFFull; break;   /* a 32-bit IN zero-extends */
    }
}

/* A skipped instruction and a delivered event end an interrupt shadow, and not the blocking of NMIs. */
static void end_shadow(struct arch_hv_vcpu *v) { v->shadow &= ~(uint64_t)(VMX_INTR_SHADOW_STI | VMX_INTR_SHADOW_MOVSS); }

/* Advancing over an instruction also ends any interrupt shadow, as on
 * SVM: the shadow is a VMCS field written at the next entry. */
static void skip_instruction(struct arch_hv_vcpu *v, unsigned len)
{
    /* No VMCS write here: the caller may be preemptible (the generic run
     * loop's advance_rip), so "is the VMCS loaded on this CPU" could change
     * between the question and the write (C1, the first SMP run: percpu's
     * check stopped it). */
    v->st.rip += len;
    end_shadow(v);
}

static void vmx_be_vcpu_advance_rip(struct arch_hv_vcpu *v, unsigned bytes)
{
    skip_instruction(v, bytes);
}

static void vmx_be_vcpu_set_rip(struct arch_hv_vcpu *v, uint64_t rip)
{
    v->st.rip = rip;
}

static uint64_t vmx_be_vcpu_rip(struct arch_hv_vcpu *v)
{
    return v->st.rip;
}

static void vmx_be_vcpu_set_irq(struct arch_hv_vcpu *v, int vector)
{
    v->offered = vector;
}

static bool vmx_be_vcpu_timer_deadline(struct arch_hv_vcpu *v, uint64_t *host_ticks)
{
    (void)v;
    (void)host_ticks;
    return false;
}

static uint32_t *vmx_be_vcpu_vapic(struct arch_hv_vcpu *v)
{
    return (g_cpu_ctls & CPU_USE_TPR_SHADOW) ? v->vapic : NULL;
}

static int vmx_be_vcpu_irq_delivered(struct arch_hv_vcpu *v)
{
    return v->irq_taken ? v->offered : -1;
}

static void vmx_be_vcpu_inject_exception(struct arch_hv_vcpu *v, uint8_t vector, bool has_error, uint32_t error)
{
    /* Real mode: no error code; an entry delivering one fails (SDM 26.2.1.3; C1, hv-guest-dr). */
    if ((v->st.cr0 & CR0_PE) == 0)
        has_error = false;
    v->pending_event = VMX_ENTRY_INTR_VALID | (vector == 2 ? VMX_ENTRY_INTR_TYPE_NMI : VMX_ENTRY_INTR_TYPE_HW) | vector |
                       (has_error ? VMX_ENTRY_INTR_ERR_VALID : 0);
    v->pending_error = error;
    if (vector != 2)
        end_shadow(v);   /* with TF set the entry would fail (SDM 26.3.1.5) */
}

/* --- entry and exit ---------------------------------------------------- */

static void write_seg(uint32_t sel_f, uint32_t base_f, uint32_t limit_f, uint32_t ar_f,
                      const struct cosmo_vcpu_seg *s)
{
    vmwrite(sel_f, s->selector);
    vmwrite(base_f, s->base);
    vmwrite(limit_f, s->limit);
    vmwrite(ar_f, hv_seg_to_vmx(s->attrib));
}

static void read_seg(uint32_t sel_f, uint32_t base_f, uint32_t limit_f, uint32_t ar_f, struct cosmo_vcpu_seg *s)
{
    s->selector = (uint16_t)vmread(sel_f);
    s->base = vmread(base_f);
    s->limit = (uint32_t)vmread(limit_f);
    s->attrib = hv_seg_from_vmx((uint32_t)vmread(ar_f));
}

/* The host state a VM exit restores. Written whenever this VMCS becomes
 * current on a CPU, because it describes that CPU. */
static void write_host_state(void)
{
    vmwrite(VMCS_HOST_CR0, read_cr0());
    vmwrite(VMCS_HOST_CR3, read_cr3());
    vmwrite(VMCS_HOST_CR4, read_cr4());
    vmwrite(VMCS_HOST_CS_SEL, read_cs() & ~7u);
    vmwrite(VMCS_HOST_DS_SEL, 0);
    vmwrite(VMCS_HOST_ES_SEL, 0);
    vmwrite(VMCS_HOST_SS_SEL, read_ss() & ~7u);
    vmwrite(VMCS_HOST_FS_SEL, 0);
    vmwrite(VMCS_HOST_GS_SEL, 0);
    vmwrite(VMCS_HOST_TR_SEL, read_tr() & ~7u);
    vmwrite(VMCS_HOST_FS_BASE, rdmsr(MSR_FS_BASE));
    vmwrite(VMCS_HOST_GS_BASE, rdmsr(MSR_GS_BASE));
    vmwrite(VMCS_HOST_TR_BASE, tss_base());
    vmwrite(VMCS_HOST_GDTR_BASE, gdt_base());
    vmwrite(VMCS_HOST_IDTR_BASE, idt_base());
    vmwrite(VMCS_HOST_EFER, rdmsr(MSR_EFER));
    vmwrite(VMCS_HOST_PAT, rdmsr(MSR_PAT));
    vmwrite(VMCS_HOST_SYSENTER_CS, 0);
    vmwrite(VMCS_HOST_SYSENTER_ESP, 0);
    vmwrite(VMCS_HOST_SYSENTER_EIP, 0);
}

/* The controls and the parts of the VMCS that never change for a vCPU. */
static void write_controls(struct arch_hv_vcpu *v)
{
    vmwrite(VMCS_PIN_CTLS, g_pin_ctls);
    vmwrite(VMCS_CPU_CTLS, g_cpu_ctls);
    vmwrite(VMCS_CPU_CTLS2, g_cpu_ctls2);
    vmwrite(VMCS_EXIT_CTLS, g_exit_ctls);
    vmwrite(VMCS_ENTRY_CTLS, g_entry_ctls);
    vmwrite(VMCS_MSR_BITMAP, g_msr_bitmap_pa);
    if (g_cpu_ctls & CPU_USE_TPR_SHADOW)
        vmwrite(VMCS_VIRTUAL_APIC_ADDR, v->vapic_pa);
    vmwrite(VMCS_EPT_POINTER, vmx_eptp(v->vm->eptp_root, false));
    vmwrite(VMCS_VPID, v->vm->vpid);
    vmwrite(VMCS_LINK_POINTER, ~0ull);
    if (g_cpu_ctls & CPU_USE_TSC_OFFSET)
        vmwrite(VMCS_TSC_OFFSET, v->tsc_offset);   /* set before the VM's first run (vcpustate.cee) */
    vmwrite(VMCS_EXCEPTION_BITMAP, hv_x86_seen_exceptions());
    vmwrite(VMCS_PF_ERROR_MASK, 0);
    vmwrite(VMCS_PF_ERROR_MATCH, 0);
    vmwrite(VMCS_CR3_TARGET_COUNT, 0);
    vmwrite(VMCS_EXIT_MSR_STORE_COUNT, 0);
    vmwrite(VMCS_EXIT_MSR_LOAD_COUNT, 0);
    vmwrite(VMCS_ENTRY_MSR_LOAD_COUNT, 0);
    /* The guest owns every CR0/CR4 bit but its fixed ones, CR4.VMXE, and
     * CR0's PE and PG: mode switches are cr_access's, which sets LMA for the
     * IA-32e entry control, as KVM does (left to the CPU, long mode without
     * that control wedged Hyper-V's nested VT-x: VM5). */
    /* CD and NW are the host's too, as KVM's KVM_VM_CR0_ALWAYS_OFF: the guest
     * sees them in the read shadow, the hardware never runs it with them. */
    vmwrite(VMCS_CR0_MASK, (g_guest_cr0_fixed0 | ~g_cr0_fixed1 | CR0_PG | 1ull /* PE */ | CR0_CD | CR0_NW) & 0xFFFFFFFFull);
    vmwrite(VMCS_CR4_MASK, CR4_VMXE);
    vmwrite(VMCS_CR4_READ_SHADOW, 0);
}

/* Paging by PAE's three levels, whose top one the CPU holds in the VMCS. */
static bool pae_paging(const struct vmx_state *s)
{
    return (s->cr0 & CR0_PG) && (s->cr4 & CR4_PAE) && !(s->efer & EFER_LMA);
}

static void load_guest_state(struct arch_hv_vcpu *v)
{
    const struct vmx_state *s = &v->st;
    vmwrite(VMCS_GUEST_INTERRUPTIBILITY, v->shadow);
    for (uint32_t i = 0; i < 4 && pae_paging(s); i++)
        vmwrite(VMCS_GUEST_PDPTE0 + 2 * i, v->pdpte[i]);
    write_seg(VMCS_GUEST_CS_SEL, VMCS_GUEST_CS_BASE, VMCS_GUEST_CS_LIMIT, VMCS_GUEST_CS_AR, &s->cs);
    write_seg(VMCS_GUEST_DS_SEL, VMCS_GUEST_DS_BASE, VMCS_GUEST_DS_LIMIT, VMCS_GUEST_DS_AR, &s->ds);
    write_seg(VMCS_GUEST_ES_SEL, VMCS_GUEST_ES_BASE, VMCS_GUEST_ES_LIMIT, VMCS_GUEST_ES_AR, &s->es);
    write_seg(VMCS_GUEST_FS_SEL, VMCS_GUEST_FS_BASE, VMCS_GUEST_FS_LIMIT, VMCS_GUEST_FS_AR, &s->fs);
    write_seg(VMCS_GUEST_GS_SEL, VMCS_GUEST_GS_BASE, VMCS_GUEST_GS_LIMIT, VMCS_GUEST_GS_AR, &s->gs);
    write_seg(VMCS_GUEST_SS_SEL, VMCS_GUEST_SS_BASE, VMCS_GUEST_SS_LIMIT, VMCS_GUEST_SS_AR, &s->ss);
    write_seg(VMCS_GUEST_LDTR_SEL, VMCS_GUEST_LDTR_BASE, VMCS_GUEST_LDTR_LIMIT, VMCS_GUEST_LDTR_AR, &s->ldtr);
    write_seg(VMCS_GUEST_TR_SEL, VMCS_GUEST_TR_BASE, VMCS_GUEST_TR_LIMIT, VMCS_GUEST_TR_AR, &s->tr);
    vmwrite(VMCS_GUEST_GDTR_BASE, s->gdtr.base);
    vmwrite(VMCS_GUEST_GDTR_LIMIT, s->gdtr.limit);
    vmwrite(VMCS_GUEST_IDTR_BASE, s->idtr.base);
    vmwrite(VMCS_GUEST_IDTR_LIMIT, s->idtr.limit);
    /* CR0 and CR4 must satisfy the fixed-bit MSRs; the guest sees what
     * it wrote through the read shadows. */
    /*
     * Never CD or NW: with them the CPU really runs the guest uncached, every
     * fetch and access, while Windows reprograms its MTRRs (which exit and are
     * kept virtual) -- on a laptop both vCPUs then crawled for minutes. EPT's
     * memory types decide caching; a guest's CD has no other effect to keep.
     */
    vmwrite(VMCS_GUEST_CR0, ((s->cr0 & ~(CR0_CD | CR0_NW)) | g_guest_cr0_fixed0) & g_cr0_fixed1);
    vmwrite(VMCS_CR0_READ_SHADOW, s->cr0);
    vmwrite(VMCS_GUEST_CR3, s->cr3);
    vmwrite(VMCS_GUEST_CR4, (s->cr4 | g_cr4_fixed0) & g_cr4_fixed1);
    vmwrite(VMCS_CR4_READ_SHADOW, s->cr4);
    vmwrite(VMCS_GUEST_DR7, s->dr7);
    vmwrite(VMCS_GUEST_RSP, s->rsp);
    vmwrite(VMCS_GUEST_RIP, s->rip);
    vmwrite(VMCS_GUEST_RFLAGS, s->rflags);
    vmwrite(VMCS_GUEST_EFER, s->efer);
    vmwrite(VMCS_GUEST_PAT, s->pat);
    vmwrite(VMCS_GUEST_SYSENTER_CS, s->sysenter_cs);
    vmwrite(VMCS_GUEST_SYSENTER_ESP, s->sysenter_esp);
    vmwrite(VMCS_GUEST_SYSENTER_EIP, s->sysenter_eip);
    vmwrite(VMCS_GUEST_ACTIVITY_STATE, 0);
    /* A single step that a shadow holds back is pending, or the entry fails (SDM 26.3.1.5): BS, for TF. */
    vmwrite(VMCS_GUEST_PENDING_DBG, (v->shadow & (VMX_INTR_SHADOW_STI | VMX_INTR_SHADOW_MOVSS)) && (s->rflags & 0x100) ? 1u << 14 : 0);
    /* A 64-bit guest needs the entry control that says so. */
    uint32_t entry = g_entry_ctls;
    if ((s->efer & EFER_LMA) && (s->cr0 & CR0_PG))
        entry |= ENTRY_CTL_IA32E_GUEST;
    else
        entry &= ~(uint32_t)ENTRY_CTL_IA32E_GUEST;
    vmwrite(VMCS_ENTRY_CTLS, entry);
}

static void save_guest_state(struct arch_hv_vcpu *v)
{
    struct vmx_state *s = &v->st;
    read_seg(VMCS_GUEST_CS_SEL, VMCS_GUEST_CS_BASE, VMCS_GUEST_CS_LIMIT, VMCS_GUEST_CS_AR, &s->cs);
    read_seg(VMCS_GUEST_DS_SEL, VMCS_GUEST_DS_BASE, VMCS_GUEST_DS_LIMIT, VMCS_GUEST_DS_AR, &s->ds);
    read_seg(VMCS_GUEST_ES_SEL, VMCS_GUEST_ES_BASE, VMCS_GUEST_ES_LIMIT, VMCS_GUEST_ES_AR, &s->es);
    read_seg(VMCS_GUEST_FS_SEL, VMCS_GUEST_FS_BASE, VMCS_GUEST_FS_LIMIT, VMCS_GUEST_FS_AR, &s->fs);
    read_seg(VMCS_GUEST_GS_SEL, VMCS_GUEST_GS_BASE, VMCS_GUEST_GS_LIMIT, VMCS_GUEST_GS_AR, &s->gs);
    read_seg(VMCS_GUEST_SS_SEL, VMCS_GUEST_SS_BASE, VMCS_GUEST_SS_LIMIT, VMCS_GUEST_SS_AR, &s->ss);
    read_seg(VMCS_GUEST_LDTR_SEL, VMCS_GUEST_LDTR_BASE, VMCS_GUEST_LDTR_LIMIT, VMCS_GUEST_LDTR_AR, &s->ldtr);
    read_seg(VMCS_GUEST_TR_SEL, VMCS_GUEST_TR_BASE, VMCS_GUEST_TR_LIMIT, VMCS_GUEST_TR_AR, &s->tr);
    s->gdtr.base = vmread(VMCS_GUEST_GDTR_BASE);
    s->gdtr.limit = (uint32_t)vmread(VMCS_GUEST_GDTR_LIMIT);
    s->idtr.base = vmread(VMCS_GUEST_IDTR_BASE);
    s->idtr.limit = (uint32_t)vmread(VMCS_GUEST_IDTR_LIMIT);
    /* A bit the guest owns (clear in the mask) is the guest's field; a masked bit is the shadow's (what it was let see). */
    uint64_t m0 = vmread(VMCS_CR0_MASK), m4 = vmread(VMCS_CR4_MASK);
    s->cr0 = (vmread(VMCS_GUEST_CR0) & ~m0) | (vmread(VMCS_CR0_READ_SHADOW) & m0);
    s->cr3 = vmread(VMCS_GUEST_CR3);
    s->cr4 = (vmread(VMCS_GUEST_CR4) & ~m4) | (vmread(VMCS_CR4_READ_SHADOW) & m4);
    s->dr7 = vmread(VMCS_GUEST_DR7);
    s->rsp = vmread(VMCS_GUEST_RSP);
    s->rip = vmread(VMCS_GUEST_RIP);
    s->rflags = vmread(VMCS_GUEST_RFLAGS);
    s->efer = vmread(VMCS_GUEST_EFER);
    s->pat = vmread(VMCS_GUEST_PAT);
    s->sysenter_cs = vmread(VMCS_GUEST_SYSENTER_CS);
    s->sysenter_esp = vmread(VMCS_GUEST_SYSENTER_ESP);
    s->sysenter_eip = vmread(VMCS_GUEST_SYSENTER_EIP);
    v->shadow = vmread(VMCS_GUEST_INTERRUPTIBILITY);
    for (uint32_t i = 0; i < 4 && pae_paging(s); i++)
        v->pdpte[i] = vmread(VMCS_GUEST_PDPTE0 + 2 * i);
}

/* Offer the manager's vector when the guest can take it. Returns whether a pending event went in. */
static bool inject_pending(struct arch_hv_vcpu *v)
{
    v->irq_taken = false;
    vmwrite(VMCS_ENTRY_INTR_INFO, 0);   /* none left by an entry abandoned for a stop */
    if (g_cpu_ctls & CPU_USE_TPR_SHADOW) {   /* vlapic.cee's, at most the TPR's class as entry requires */
        uint32_t thr = v->vapic[0xFF0 / 4] & 15u, cls = (v->vapic[0x80 / 4] >> 4) & 15u;
        vmwrite(VMCS_TPR_THRESHOLD, thr < cls ? thr : cls);
    }
    /* An NMI waits while the guest blocks NMIs (SDM 26.3.1.5); vlapic.cee keeps one until its IRET. */
    if (v->pending_event && ((v->pending_event & 0x700u) != VMX_ENTRY_INTR_TYPE_NMI ||
        !(vmread(VMCS_GUEST_INTERRUPTIBILITY) & (VMX_INTR_SHADOW_STI | VMX_INTR_SHADOW_MOVSS | VMX_INTR_BLOCK_NMI)))) {
        vmwrite(VMCS_ENTRY_INTR_INFO, v->pending_event);
        if (v->pending_event & VMX_ENTRY_INTR_ERR_VALID)
            vmwrite(VMCS_ENTRY_EXCEPTION_ERR, v->pending_error);
        vmwrite(VMCS_ENTRY_INSTR_LEN, v->pending_len);
        vmwrite(VMCS_CPU_CTLS, g_cpu_ctls | (v->offered >= 0 ? CPU_INTR_WINDOW : 0));   /* the vector's turn is next */
        return true;   /* kept until an entry delivers it: an abandoned one does not */
    }
    vmwrite(VMCS_CPU_CTLS, g_cpu_ctls);   /* a window asked for before may have nothing to wait for now */
    if (v->offered < 0)
        return false;
    bool interruptible = (v->st.rflags & 0x200) != 0 &&
                         (vmread(VMCS_GUEST_INTERRUPTIBILITY) & (VMX_INTR_SHADOW_STI | VMX_INTR_SHADOW_MOVSS)) == 0;
    if (!interruptible) {
        /* Ask to be told the moment it becomes interruptible. */
        vmwrite(VMCS_CPU_CTLS, g_cpu_ctls | CPU_INTR_WINDOW);
        return false;
    }
    vmwrite(VMCS_ENTRY_INTR_INFO, VMX_ENTRY_INTR_VALID | VMX_ENTRY_INTR_TYPE_EXT | (uint32_t)v->offered);
    v->irq_taken = true;
    return false;
}

/* A guest GPR by a 4-bit encoding field (an exit qualification's). */
static uint64_t *gpr_by_number(struct arch_hv_vcpu *v, unsigned n)
{
    return gpr_slot(v, n & 15u);
}

/* MOV to or from a debug register (exit 29): crwrite.cee. */
static void mov_dr(struct arch_hv_vcpu *v)
{
    bool long_mode = (v->st.efer & EFER_LMA) != 0 && (v->st.cs.attrib & COSMO_SEG_L) != 0;
    uint8_t fault = hv_x86_dr_access(v->exit_qual, gpr_by_number(v, (unsigned)((v->exit_qual >> 8) & 15u)), v->st.cr4,
                                     long_mode, (v->st.ss.attrib >> 5) & 3u, v->dr, &v->st.dr6, &v->st.dr7);
    if (fault)
        vmx_be_vcpu_inject_exception(v, fault, fault == 13, 0);
    else
        skip_instruction(v, v->exit_instr_len);
}

/* MOV to or from a control register, CLTS and LMSW (exit 28): crwrite.cee, which makes CR8 an MSR exit (its TPR). */
int hv_x86_cr_access(uint64_t, uint64_t *, uint64_t *, uint64_t *, uint64_t *, uint64_t *, uint32_t *, bool *);
static enum hv_exit_kind cr_access(struct arch_hv_vcpu *v, struct hv_exit *out)
{
    int rc = hv_x86_cr_access(v->exit_qual | (uint64_t)v->exit_instr_len << 32,
                              gpr_by_number(v, (unsigned)((v->exit_qual >> 8) & 15u)), &v->st.cr0, &v->st.cr3, &v->st.cr4,
                              &v->st.efer, &out->msr.index, &out->msr.write);
    if (rc < 0)
        vmx_be_vcpu_inject_exception(v, 13, true, 0);
    else if (rc == 0)
        skip_instruction(v, v->exit_instr_len);
    v->flush_tlb = true;   /* CR0.PE/PG or CR4.VMXE: a real CPU flushes on a paging-mode change */
    return rc > 0 ? HV_EXIT_MSR : HV_EXIT_INTR;
}

static int decode_exit(struct arch_hv_vcpu *v, struct hv_exit *out)
{
    uint32_t reason = v->exit_reason & VMX_EXIT_REASON_MASK;
    if (v->exit_reason & VMX_EXIT_ENTRY_FAILURE) {
        out->kind = HV_EXIT_FAIL;
        out->fail.code = reason;
        out->fail.info1 = v->exit_qual;
        out->fail.info2 = v->exit_vm_error;
        return 0;
    }
    switch (reason) {
    case VMX_EXIT_EXCEPTION_NMI: {   /* it takes the place of an event it cut short; its error code, #AC's, is 0 */
        uint32_t event = hv_x86_exception(v->exit_intr_info, v->exit_qual, &v->st.dr6, &v->st.dr7);
        if (event) {
            v->pending_event = event;
            v->pending_error = 0;
            v->pending_len = (event & 0x400) ? v->exit_instr_len : 0;   /* INT1's; else undefined */
            end_shadow(v);
        }
        out->kind = HV_EXIT_INTR;
        return 0;
    }
    case VMX_EXIT_EXT_INTERRUPT:
    case VMX_EXIT_INIT:
    case VMX_EXIT_SIPI:
    case VMX_EXIT_INTR_WINDOW:
    case VMX_EXIT_NMI_WINDOW:
    case VMX_EXIT_PAUSE:
    case VMX_EXIT_TPR_BELOW:   /* the TPR fell below a held-back request: the next entry offers it */
        out->kind = HV_EXIT_INTR;
        return 0;
    case VMX_EXIT_HLT:
        skip_instruction(v, v->exit_instr_len);
        out->kind = HV_EXIT_HLT;
        return 0;
    case VMX_EXIT_CPUID:
        out->kind = HV_EXIT_CPUID;
        return 0;
    case VMX_EXIT_RDPMC:
        /* No PMU is offered to a guest: #GP(0), as on SVM. */
        vmx_be_vcpu_inject_exception(v, 13, true, 0);
        out->kind = HV_EXIT_INTR;
        return 0;
    case VMX_EXIT_CR_ACCESS:
        out->kind = cr_access(v, out);
        return 0;
    case VMX_EXIT_DR_ACCESS:
        mov_dr(v);
        out->kind = HV_EXIT_INTR;
        return 0;
    case VMX_EXIT_INVD:
    case VMX_EXIT_WBINVD:
        skip_instruction(v, v->exit_instr_len);   /* a no-op: the guest's caches are coherent */
        out->kind = HV_EXIT_INTR;
        return 0;
    case VMX_EXIT_IO: {
        struct vmx_io io = vmx_decode_io(v->exit_qual);
        out->kind = HV_EXIT_IO;
        out->io.port = io.port;
        out->io.size = io.size;
        out->io.write = !io.in;
        out->io.string = io.string;
        out->io.rep = io.rep;
        out->io.addr_bytes = 0;
        out->io.seg = 0xFF;
        if (io.string && g_ins_outs_info) {
            /* VM-exit instruction information: bits 9:7 the address size
             * (0 16-bit, 1 32-bit, 2 64-bit), bits 17:15 the segment. */
            uint32_t info = v->exit_instr_info;
            unsigned as = (info >> 7) & 7u;
            out->io.addr_bytes = as == 0 ? 2 : as == 1 ? 4 : as == 2 ? 8 : 0;
            out->io.seg = (uint8_t)((info >> 15) & 7u);
            /* 16-bit in 64-bit mode is impossible (Hyper-V leaves the field
             * 0): string I/O then takes the mode's own size (VM5). */
            if (as == 0 && (v->st.efer & EFER_LMA) && (v->st.cs.attrib & COSMO_SEG_L)) {
                out->io.addr_bytes = 0;
                out->io.seg = 0xFF;
            }
        }
        out->io.next_rip = v->st.rip + v->exit_instr_len;
        return 0;
    }
    case VMX_EXIT_RDMSR:
    case VMX_EXIT_WRMSR:
        out->kind = HV_EXIT_MSR;
        out->msr.index = (uint32_t)v->gprs.rcx;
        out->msr.write = reason == VMX_EXIT_WRMSR;
        return 0;
    case VMX_EXIT_VMCALL:
        skip_instruction(v, v->exit_instr_len);
        out->kind = HV_EXIT_HYPERCALL;
        return 0;
    case VMX_EXIT_EPT_VIOLATION:
        out->kind = HV_EXIT_MMIO;
        out->mmio.gpa = v->exit_gpa;
        out->mmio.write = (v->exit_qual & (1u << 1)) != 0;
        out->mmio.size = 0;   /* the run loop decodes the instruction (mmiodec.cee) */
        return 0;
    case VMX_EXIT_TRIPLE_FAULT:
        out->kind = HV_EXIT_SHUTDOWN;
        return 0;
    case VMX_EXIT_XSETBV:
        /* The guest's XCR0 is validated by the same rule as on SVM. */
        {
            uint64_t want = (v->gprs.rdx << 32) | (uint32_t)v->gprs.rax;
            if ((uint32_t)v->gprs.rcx != 0 || !hv_xcr0_valid(want)) {
                vmx_be_vcpu_inject_exception(v, 13, true, 0);   /* #GP */
            } else {
                v->guest_xcr0 = want;
                skip_instruction(v, v->exit_instr_len);
            }
        }
        out->kind = HV_EXIT_INTR;
        return 0;
    case VMX_EXIT_VMCLEAR:
    case VMX_EXIT_VMLAUNCH:
    case VMX_EXIT_VMPTRLD:
    case VMX_EXIT_VMPTRST:
    case VMX_EXIT_VMREAD:
    case VMX_EXIT_VMRESUME:
    case VMX_EXIT_VMWRITE:
    case VMX_EXIT_VMXOFF:
    case VMX_EXIT_VMXON:
    case VMX_EXIT_INVEPT:
    case VMX_EXIT_MWAIT:
    case VMX_EXIT_MONITOR:
        /* The guest is not a hypervisor and has no MONITOR: #UD. */
        vmx_be_vcpu_inject_exception(v, 6, false, 0);
        out->kind = HV_EXIT_INTR;
        return 0;
    default:
        out->kind = HV_EXIT_FAIL;
        out->fail.code = reason;
        out->fail.info1 = v->exit_qual;
        out->fail.info2 = v->exit_intr_info;
        if (v->unknown_exits++ == 0)
            kwarn("vmx: vpid %u: exit reason %u qualification 0x%llx rip 0x%llx", v->vm->vpid, reason,
                  (unsigned long long)v->exit_qual, (unsigned long long)v->st.rip);
        return 0;
    }
}

/* The generic layer's stop handshake (kernel/hvkick.h); NULL leaves this
 * backend running exactly as it did before the kick existed. */
static void vmx_be_vcpu_set_kick(struct arch_hv_vcpu *v, struct hv_kick *k)
{
    v->kick = k;
}

static int vmx_be_vcpu_run(struct arch_hv_vcpu *v, struct hv_exit *out)
{
    const struct x86_fpu_info *fi = x86_fpu_info();
    arch_irq_state_t s;
    int cpu;
    for (;;) {
        /* A VMCS current on another CPU is cleared there first (vmcs_clear), with
         * interrupts on; and again if this thread moved before they went off. */
        if (v->loaded_cpu >= 0 && v->loaded_cpu != (int)raw_cpu_id())
            vmcs_clear(v);
        s = arch_irq_save();
        cpu = (int)this_cpu()->cpu_id;
        if (v->loaded_cpu < 0 || v->loaded_cpu == cpu)
            break;
        arch_irq_restore(s);
    }
    struct vmx_cpu *c = enable_this_cpu();
    if (c == NULL) {
        arch_irq_restore(s);
        return -ENOMEM;
    }
    __atomic_or_fetch(&v->vm->ran_on, CPUMASK_OF(cpu), __ATOMIC_RELEASE);
    if (v->loaded_cpu != cpu) {
        /* A VMCS new to this CPU (cleared where it was current, above):
         * launch rather than resume. */
        if (!vmptrld(v->vmcs_pa)) {
            arch_irq_restore(s);
            kerror("vmx: VMPTRLD refused on CPU %d", cpu);
            return -EIO;
        }
        c->current_vmcs = v->vmcs_pa;
        v->loaded_cpu = cpu;
        v->launched = false;
        write_controls(v);
        v->flush_tlb = true;   /* its guest's INVLPGs since it last ran here reached another CPU */
    }
    /*
     * Active here but not current: another vCPU's VMPTRLD (or VMCLEAR) came
     * between. Without this VMRESUME ran on that vCPU's VMCS, or on none
     * ("VM-instruction error 0": a laptop's 2 vCPUs on one of its 8 CPUs,
     * and nested Hyper-V's with --cpus 4). VMPTRLD keeps the launch state.
     */
    if (c->current_vmcs != v->vmcs_pa) {
        if (!vmptrld(v->vmcs_pa)) {
            arch_irq_restore(s);
            kerror("vmx: VMPTRLD refused on CPU %d", cpu);
            return -EIO;
        }
        c->current_vmcs = v->vmcs_pa;
    }
    /*
     * One VPID serves all of a VM's vCPUs, and an entry flushes nothing: what
     * another vCPU left in this CPU's TLB, or this one before a mode switch,
     * would translate for it. A laptop's AP (Windows' start-up code, paging
     * just on) fetched through a stale entry and triple-faulted; nested
     * Hyper-V hid it. Flush when the vCPU changes and when it asked to.
     */
    if (v->vm->vpid && (v->flush_tlb || c->last_vcpu != v || c->last_vpid != v->vm->vpid)) {
        invvpid(2 /* all contexts */, v->vm->vpid);
        c->last_vcpu = v;
        c->last_vpid = v->vm->vpid;
        v->flush_tlb = false;
    }
    write_host_state();   /* the CPU may have changed CR3 or a base since the last run */
    load_guest_state(v);
    bool given = inject_pending(v);

    /* The stop handshake, inside IRQs-off and immediately around the entry
     * (kernel/hvkick.h): publish that this CPU is entering, then look once
     * more for a stop. A stop set before that look means we do not enter at
     * all; one set after it leaves the IPI pending, and PIN_EXT_INTR_EXITING
     * turns it into an exit on the instruction after VMLAUNCH.
     */
    if (v->kick) {
        hv_kick_entering(v->kick, (unsigned)cpu);
        if (hv_kick_stopped(v->kick)) {
            hv_kick_left(v->kick);
            arch_irq_restore(s);
            out->kind = HV_EXIT_STOPPED;
            return 0;
        }
    }

    /* The guest rule of arch/fpu.h, identical to SVM's. */
    bool owner = x86_fpu_save_current();
    x86_fpu_area_restore(v->fpu);
    if (fi->xsave)
        xsetbv(0, v->guest_xcr0);
    /* The SYSCALL MSRs, KERNEL_GS_BASE and TSC_AUX have no VMCS fields: the guest's
     * go into the CPU for the run and come back out after it (its SWAPGS
     * changes KERNEL_GS_BASE in place). Left as the host's, the guest's
     * first SYSCALL entered CosmoOS's own entry point. */
    static const uint32_t swapped[] = { MSR_STAR, MSR_LSTAR, MSR_CSTAR, MSR_SFMASK, MSR_KERNEL_GS_BASE, MSR_TSC_AUX };
    uint64_t *const slots[] = { &v->st.star, &v->st.lstar, &v->st.cstar, &v->st.sfmask, &v->st.kernel_gs_base,
                                &v->st.tsc_aux };
    uint64_t host_msrs[6];
    int swaps = (g_cpu_ctls2 & CPU2_ENABLE_RDTSCP) ? 6 : 5;   /* TSC_AUX exists where RDTSCP does */
    uint32_t refused = 0;   /* the MSR; msrValid says what a CPU takes; one that refuses more fails the entry, not the host */
    for (int i = 0; i < swaps; i++) {
        host_msrs[i] = rdmsr(swapped[i]);
        if (!x86_wrmsr_try(swapped[i], *slots[i]))
            refused = swapped[i];
    }
    x86_spec_guest(this_cpu()->cpu_id, v->vmcs_pa); uint32_t failed = refused ? 1u : vmx_run(&v->gprs, v->launched ? 1u : 0u);
    if (given)
        v->pending_event = 0;   /* delivered, or cut short and read back below */
    for (int i = 0; i < swaps; i++) {
        if (!refused)   /* else the CPU has the host's in the one it refused */
            *slots[i] = rdmsr(swapped[i]);
        wrmsr(swapped[i], host_msrs[i]);
    }
    if (fi->xsave)
        xsetbv(0, fi->xcr0);
    x86_fpu_area_save(v->fpu);
    if (!owner || !x86_fpu_restore_current())
        x86_fpu_area_restore(x86_fpu_reset_image());

    if (v->kick)
        hv_kick_left(v->kick);

    if (failed) {
        uint64_t err = refused ? 0 : vmread(VMCS_INSTRUCTION_ERROR);
        arch_irq_restore(s);
        out->kind = HV_EXIT_FAIL;
        out->fail.code = 0;
        out->fail.info1 = err;
        out->fail.info2 = refused;
        kerror("vmx: entry failed, VM-instruction error %llu, refused MSR 0x%x", (unsigned long long)err, refused);
        return 0;
    }
    v->exit_reason = (uint32_t)vmread(VMCS_EXIT_REASON);
    if (!(v->exit_reason >> 31))   /* an entry the guest's state failed launches nothing (SDM 27.8) */
        v->launched = true;
    v->exit_qual = vmread(VMCS_EXIT_QUALIFICATION);
    v->exit_instr_len = (uint32_t)vmread(VMCS_EXIT_INSTR_LEN);
    v->exit_intr_info = (uint32_t)vmread(VMCS_EXIT_INTR_INFO);
    v->exit_gpa = vmread(VMCS_GUEST_PHYS_ADDR);
    v->exit_instr_info = (uint32_t)vmread(VMCS_EXIT_INSTR_INFO);   /* the decoder runs after the restore: */
    v->exit_vm_error = vmread(VMCS_INSTRUCTION_ERROR);            /* no VMREAD there (another VMCS may be current) */
    /* A delivery the exit cut short (SDM 27.2.4): the offered vector stays requested, anything else goes in again. */
    uint32_t cut = (uint32_t)vmread(VMCS_IDT_VECTORING_INFO);
    if ((cut & VMX_ENTRY_INTR_VALID) && v->irq_taken && (cut & 0x7FFu) == (uint32_t)v->offered) {
        v->irq_taken = false;
    } else if (cut & VMX_ENTRY_INTR_VALID) {
        v->pending_event = cut & 0x80000FFFu;
        v->pending_error = (uint32_t)vmread(VMCS_IDT_VECTORING_ERROR);
        v->pending_len = (cut & 0x400) ? v->exit_instr_len : 0;   /* a software event's; else undefined */
    }
    save_guest_state(v);
    v->shadow = hv_x86_nmi_blocking(v->shadow, cut, v->exit_reason, v->exit_qual);
    /* An external interrupt exits with the host's IDT not yet consulted: restoring the flags runs its handler. */
    arch_irq_restore(s);
    return decode_exit(v, out);
}

static void vmx_be_vcpu_parts(struct arch_hv_vcpu *v, struct hv_vcpu_parts *o)
{
    *o = (struct hv_vcpu_parts){ .dr = v->dr, .xcr0 = &v->guest_xcr0, .fpu = v->fpu,
                                 .fpu_size = x86_fpu_info()->area_size, .event = &v->pending_event,
                                 .event_error = &v->pending_error, .event_len = &v->pending_len, .shadow = &v->shadow,
                                 .nmi_shadow = VMX_INTR_SHADOW_STI | VMX_INTR_SHADOW_MOVSS | VMX_INTR_BLOCK_NMI,
                                 .pdpte = v->pdpte,
                                 .tsc_offset = (g_cpu_ctls & CPU_USE_TSC_OFFSET) ? &v->tsc_offset : NULL };
}

const struct hv_backend vmx_backend = {
    .vcpu_parts = vmx_be_vcpu_parts,
    .probe = vmx_be_probe,
    .vm_create = vmx_be_vm_create,
    .vm_destroy = vmx_be_vm_destroy,
    .vm_map = vmx_be_vm_map,
    .vm_unmap = vmx_be_vm_unmap,
    .vm_query = vmx_be_vm_query,
    .vm_log = vmx_be_vm_log,
    .vm_raise_spi = vmx_be_vm_spi,
    .vm_lower_spi = vmx_be_vm_spi,
    .vcpu_create = vmx_be_vcpu_create,
    .vcpu_destroy = vmx_be_vcpu_destroy,
    .vcpu_get_state = vmx_be_vcpu_get_state,
    .vcpu_set_state = vmx_be_vcpu_set_state,
    .vcpu_run = vmx_be_vcpu_run,
    .vcpu_set_kick = vmx_be_vcpu_set_kick,
    .vcpu_set_irq = vmx_be_vcpu_set_irq,
    .vcpu_vapic = vmx_be_vcpu_vapic,
    .vcpu_irq_delivered = vmx_be_vcpu_irq_delivered,
    .vcpu_timer_deadline = vmx_be_vcpu_timer_deadline,
    .vcpu_inject_exception = vmx_be_vcpu_inject_exception,
    .vcpu_advance_rip = vmx_be_vcpu_advance_rip,
    .vcpu_set_rip = vmx_be_vcpu_set_rip,
    .vcpu_rip = vmx_be_vcpu_rip,
    .vcpu_guest_efer = vmx_be_vcpu_guest_efer,
    .vcpu_set_guest_efer = vmx_be_vcpu_set_guest_efer,
    .vcpu_msr = vmx_be_vcpu_msr,
    .vcpu_xstate_enabled = vmx_be_vcpu_xstate_enabled,
    .vcpu_write_rax = vmx_be_vcpu_write_rax,
    .vcpu_read_gpr = vmx_be_vcpu_read_gpr,
    .vcpu_write_gpr = vmx_be_vcpu_write_gpr,
};
