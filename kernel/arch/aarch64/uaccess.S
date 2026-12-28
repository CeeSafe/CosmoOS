/*
 * uaccess.S - The user copy primitive with exception fixups
 * (docs/kernel/memory/design.md §6.1).
 *
 * size_t arch_copy_user_raw(void *dst, const void *src, size_t n)
 *   x0 = dst, x1 = src, x2 = n; returns bytes not copied in x0.
 *
 * Eight bytes at a time when both pointers are 8-byte aligned, else one
 * byte at a time (SCTLR_EL1.A is not assumed clear). Every load and
 * store is listed in the exception table; the fixup computes what is
 * left from the destination cursor, which the faulting element has not
 * advanced. The caller has cleared PAN; nothing here changes it.
 *
 * size_t arch_swap_user_raw(void *word, uint32_t was, uint32_t next, uint32_t *seen)
 *   x0 = word (aligned), w1 = was, w2 = next, x3 = seen; 0 in x0, or 1 when the word could not be reached. A fault that
 *   is serviced on the store has lost the exclusive monitor, and the pair is tried again.
 */
    .section .text, "ax", @progbits
    .globl arch_copy_user_raw
    .type arch_copy_user_raw, @function
arch_copy_user_raw:
    add x3, x0, x2              /* end of the destination */
    mov x4, x0                  /* destination cursor */
    orr x6, x0, x1
    tst x6, #7
    b.ne 3f
    cmp x2, #8
    b.lo 3f
1:  ldr x5, [x1]
2:  str x5, [x4]
    add x1, x1, #8
    add x4, x4, #8
    sub x2, x2, #8
    cmp x2, #8
    b.hs 1b
3:  cbz x2, 6f
4:  ldrb w5, [x1]
5:  strb w5, [x4]
    add x1, x1, #1
    add x4, x4, #1
    subs x2, x2, #1
    b.ne 4b
6:  mov x0, #0
    ret
9:  sub x0, x3, x4              /* bytes not copied */
    ret
    .size arch_copy_user_raw, . - arch_copy_user_raw

    .globl arch_swap_user_raw
    .type arch_swap_user_raw, @function
arch_swap_user_raw:
11: ldaxr w5, [x0]
    cmp w5, w1
    b.ne 13f
12: stlxr w6, w2, [x0]
    cbnz w6, 11b
    b 14f
13: clrex
14: str w5, [x3]                /* what was there */
    mov x0, #0
    ret
19: clrex
    mov x0, #1
    ret
    .size arch_swap_user_raw, . - arch_swap_user_raw

    .pushsection .ex_table, "a", @progbits
    .balign 4
    .long 1b - ., 9b - .
    .long 2b - ., 9b - .
    .long 4b - ., 9b - .
    .long 5b - ., 9b - .
    .long 11b - ., 19b - .
    .long 12b - ., 19b - .
    .popsection
