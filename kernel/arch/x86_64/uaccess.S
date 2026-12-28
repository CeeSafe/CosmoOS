/*
 * uaccess.S - The user copy primitive with exception fixups
 * (docs/kernel/memory/design.md §6.1).
 *
 * size_t arch_copy_user_raw(void *dst, const void *src, size_t n)
 *   rdi = dst, rsi = src, rdx = n; returns bytes not copied in rax.
 *
 * One `rep movsb` (fast with ERMS, correct everywhere). A fault inside
 * it leaves rcx = the bytes still to copy and rip at the instruction; the
 * fault handler resumes at the fixup, which returns that count. The
 * caller has opened the STAC window; nothing here changes it.
 *
 * size_t arch_swap_user_raw(void *word, uint32_t was, uint32_t next, uint32_t *seen)
 *   rdi = word, esi = was, edx = next, rcx = seen; 0 in rax, or not 0 when the word could not be reached.
 */
    .section .text, "ax", @progbits
    .globl arch_copy_user_raw
    .type arch_copy_user_raw, @function
arch_copy_user_raw:
    mov %rdx, %rcx
    cld
1:  rep movsb
    xor %eax, %eax
    ret
9:  mov %rcx, %rax
    ret
    .size arch_copy_user_raw, . - arch_copy_user_raw

    .globl arch_swap_user_raw
    .type arch_swap_user_raw, @function
arch_swap_user_raw:
    mov %esi, %eax
2:  lock cmpxchg %edx, (%rdi)
    mov %eax, (%rcx)            /* what was there */
    xor %eax, %eax
    ret
8:  mov $1, %eax
    ret
    .size arch_swap_user_raw, . - arch_swap_user_raw

    .pushsection .ex_table, "a", @progbits
    .balign 4
    .long 1b - ., 9b - .
    .long 2b - ., 8b - .
    .popsection

    .section .note.GNU-stack, "", @progbits
