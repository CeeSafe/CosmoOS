/* hv_internal.h - Shared between the files of kernel-services/virtualization/. */

#ifndef HV_INTERNAL_H
#define HV_INTERNAL_H

#include <kernel/hv.h>

/* The guest-physical window (guestmem.c): 64 GiB on x86, where EPT and NPT
 * walk four levels and a 4 GiB guest has RAM above the PCI hole (roadmap 2.0
 * VM5); 4 GiB on AArch64, whose stage-2 walker does not check a CPU's
 * narrower IPA range. */
#if defined(__x86_64__)
#define HV_GPA_LIMIT    (1ull << 36)
#else
#define HV_GPA_LIMIT    (1ull << 32)
#endif

/* vmm.c */
int hv_register_vm(struct vm *vm);
void hv_unregister_vm(struct vm *vm);

/* guestmem.c */
void guestmem_release(struct vm *vm);

/* vmdev.c */
void vmdev_init(struct vm *vm);
/* 0 handled, -ENODEV no device claims the port. */
int vmdev_pio(struct vm *vm, uint16_t port, bool write, unsigned size, uint32_t *value);
/* strio.cee: x86 INS/OUTS, element by element (1: an element for the owner, OUTS's bytes in *value). */
int hv_string_io(struct vm *vm, struct arch_hv_vcpu *arch, struct vcpu_ins *ins, uint16_t port, uint8_t size, bool write,
                 bool rep, uint8_t addr_bytes, uint8_t seg, uint64_t next_rip, uint32_t *value);
void hv_ins_complete(struct vm *vm, struct arch_hv_vcpu *arch, struct vcpu_ins *ins, uint32_t value);
/* memfile.cee: guest memory from a memory file (VM0). */
int vm_mem_add_from(struct vm *vm, uint64_t gpa, uint64_t len, struct vnode *vn, uint64_t off);
bool vm_file_hold(struct vnode *vn);
void vm_file_release(struct vnode *vn);
struct page *vm_file_page(struct vnode *vn, uint64_t off);
/* changes.cee: the log of changed pages. `wrote` under the VM's lock; `fault`: the guest's write is to run again. */
int vm_changes_start(struct vm *vm);
int64_t vm_changes_take(struct vm *vm, uint64_t gpa, uint64_t len, uint64_t *out);
int vm_changes_stop(struct vm *vm);
void vm_changes_wrote(struct vm *vm, uint64_t gpa, uint64_t len);
bool vm_changes_fault(struct vm *vm, uint64_t gpa);
/* evchan.cee: ioevents and irqfds (VM0). */
int vm_ioevent(struct vm *vm, unsigned kind, uint64_t addr, uint64_t len, struct kobject *efd);
int vm_irqfd(struct vm *vm, struct kobject *efd, unsigned index, unsigned vector);
void vm_evchan_release(struct vm *vm);
void vm_evchan_vcpu_gone(struct vm *vm, struct vcpu *v);
/* 0 when a device completed the access (a read's result in *value), -ENODEV when none claims the address. */
int vmdev_mmio(struct vm *vm, uint64_t gpa, bool write, unsigned size, uint64_t *value);
/* The one place a read's result becomes a register: zero-extended to
 * `size`, sign-extended if `sse`; AArch64 clears the upper 32 bits if not
 * `sf`, x86 writes a `dst`-byte destination by its rules; 31 discards. */
void hv_mmio_complete_read(struct vcpu *v, unsigned size, bool sse, bool sf, unsigned dst, unsigned reg, uint64_t value);
/* mmiodec.cee: x86 MMIO exits described (VM4); a read completed by x86's rules; the decoder; strio.cee's fetch. */
void hv_x86_mmio_decode(struct vm *vm, struct arch_hv_vcpu *arch, struct hv_exit_mmio *m);
void hv_x86_mmio_load(struct arch_hv_vcpu *arch, unsigned size, bool sse, unsigned dst, unsigned reg, uint64_t value);
bool hv_x86_decode(const uint8_t *code, size_t avail, unsigned op_default, unsigned addr_default, struct hv_exit_mmio *out);
size_t hv_x86_read_linear(struct vm *vm, const struct cosmo_vcpu_regs *regs, uint64_t lin, uint8_t *buf, size_t len);
void vm_console_put(struct vm *vm, const uint8_t *bytes, size_t n);

/* The PL011 (vuart.c): created per VM on AArch64 and registered as `dev`. */
struct vuart;
struct vuart *vuart_create(struct vm *vm, struct vm_device *dev);
void vuart_destroy(struct vuart *u);
int64_t vuart_write(struct vuart *u, const void *buf, size_t len);

/* Before an entry: every device whose line is up raises it, so level lines stay delivered. */
void vmdev_reassert(struct vm *vm);

/* vlapic.cee: a vCPU's local APIC (VM4). */
int vlapic_create(struct vm *vm, struct vcpu *v);
void vlapic_destroy(struct vcpu *v);
int vlapic_mmio(struct vcpu *v, uint64_t gpa, bool write, unsigned size, uint64_t *value);
bool vlapic_halt(struct vcpu *v);
int vlapic_startup(struct vcpu *v);
int vm_irqchip(struct vm *vm);
/* vcpustate.cee: the whole state of a vCPU, and of a VM; the VM's TSC in a new vCPU, under the VM's lock. */
int64_t vcpu_state(struct vcpu *v, void *buf, size_t len, bool set);
int64_t vm_state(struct vm *vm, void *buf, size_t len, bool set);
bool vcpu_give_tsc(struct vm *vm, struct vcpu *v);
/* vintr.c */
void vintr_init(struct vcpu *v);
int vintr_take_lowest(struct vcpu *v);        /* the vector to offer, -1 none (not cleared) */
void vintr_clear(struct vcpu *v, int vector);
bool vintr_any(struct vcpu *v);

/* vcpu.c */
void vcpu_emulate_cpuid(struct vcpu *v);
/* 0 handled (rip advanced), -ENOENT: #GP was injected. */
int vcpu_emulate_msr(struct vcpu *v, uint32_t index, bool write);   /* msr.cee */

#endif /* HV_INTERNAL_H */
