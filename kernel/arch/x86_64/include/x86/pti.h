/* x86/pti.h - Page tables of their own for programs (pti.cee, x86/entry.inc). */
#ifndef X86_PTI_H
#define X86_PTI_H

#include <kernel/types.h>

extern bool x86_pti_on;   /* spec_ops.S: decided by the boot CPU before the kernel's own tables, never written after */
extern const uint8_t x86_isr_stubs_pti[];
void x86_syscall_entry_pti(void);
void x86_pti_add_cpu(void *entry_page, const uintptr_t *ist_top);
void x86_pti_start(void);
void x86_pti_fill(uint64_t *table);

/* linker.ld: the entries' text, whole pages. */
extern const uint8_t __entry_text_start[], __entry_text_end[];
static inline uintptr_t x86_pti_text(bool end) { return (uintptr_t)(end ? __entry_text_end : __entry_text_start); }
void *x86_idt_page(void);   /* idt.c */

#endif /* X86_PTI_H */
