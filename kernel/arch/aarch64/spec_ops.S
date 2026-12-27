/*
 * spec_ops.S - The parts of the speculation policy that are instructions
 * (docs/kernel/security/speculation.md; spec.cee decides).
 *
 * aarch64_spec_entry says how an entry from EL0 begins (vectors.S,
 * clear_history): 0, a number of branches, or a flag -- bit 31 CLRBHB,
 * bit 30 the firmware's SMCCC_ARCH_WORKAROUND_3, with bit 29 by SMC. It
 * only grows, as CPUs start.
 */

    .section .data, "aw", @progbits
    .globl aarch64_spec_entry
    .balign 4
    .type aarch64_spec_entry, @object
aarch64_spec_entry:
    .word 0
    .size aarch64_spec_entry, 4

    .section .text, "ax", @progbits

    /* void aarch64_spec_set_entry(uint32_t how) */
    .globl aarch64_spec_set_entry
    .type aarch64_spec_set_entry, @function
aarch64_spec_set_entry:
    adrp x1, aarch64_spec_entry
    str w0, [x1, :lo12:aarch64_spec_entry]
    ret
    .size aarch64_spec_set_entry, . - aarch64_spec_set_entry

    /* void aarch64_spec_guest_left(void): what an entry from EL0 begins
     * with (vectors.S, clear_history), for the return from a guest: its
     * branches are in the history too, and the kernel's next indirect one
     * has not come yet. Leaf, no stack; x0-x3 are the firmware call's. */
    .globl aarch64_spec_guest_left
    .type aarch64_spec_guest_left, @function
aarch64_spec_guest_left:
    adrp x9, aarch64_spec_entry
    ldr w9, [x9, :lo12:aarch64_spec_entry]
    cbz w9, 5f
    tbnz w9, #31, 2f
    tbnz w9, #30, 3f
1:  b . + 4
    subs w9, w9, #1
    b.ne 1b
    dsb nsh
    b 4f
2:  hint #22                    /* CLRBHB */
    b 4f
3:  mov w0, #0x3FFF             /* SMCCC_ARCH_WORKAROUND_3 */
    movk w0, #0x8000, lsl #16
    tbnz w9, #29, 6f
    hvc #0
    b 4f
6:  smc #0
4:  isb
5:  ret
    .size aarch64_spec_guest_left, . - aarch64_spec_guest_left

    /* void aarch64_spec_read_ids(uint64_t ids[5]) */
    .globl aarch64_spec_read_ids
    .type aarch64_spec_read_ids, @function
aarch64_spec_read_ids:
    mrs x1, midr_el1
    mrs x2, id_aa64pfr0_el1
    stp x1, x2, [x0]
    mrs x1, id_aa64mmfr1_el1
    mrs x2, S3_0_c0_c6_2        /* ID_AA64ISAR2_EL1 */
    stp x1, x2, [x0, #16]
    mrs x1, id_aa64pfr1_el1
    str x1, [x0, #32]
    ret
    .size aarch64_spec_read_ids, . - aarch64_spec_read_ids

    /* uint64_t aarch64_spec_read_sctlr(void) */
    .globl aarch64_spec_read_sctlr
    .type aarch64_spec_read_sctlr, @function
aarch64_spec_read_sctlr:
    mrs x0, sctlr_el1
    ret
    .size aarch64_spec_read_sctlr, . - aarch64_spec_read_sctlr

    /* int64_t aarch64_smccc(bool hvc, uint32_t function, uint64_t argument):
     * a call to the firmware, by the convention that leaves x4 on alone;
     * a 32-bit answer, sign extended. */
    .globl aarch64_smccc
    .type aarch64_smccc, @function
aarch64_smccc:
    mov w4, w0
    mov w0, w1
    mov x1, x2
    mov x2, xzr
    mov x3, xzr
    cbz w4, 1f
    hvc #0
    b 2f
1:  smc #0
2:  sxtw x0, w0
    ret
    .size aarch64_smccc, . - aarch64_smccc

    /* uint64_t arch_index_nospec(uint64_t index, uint64_t count): `index`
     * when it is below `count`, and 0 otherwise -- also on a path the
     * processor only guessed: CSDB (hint #20) holds back what would use a
     * predicted select (arch/cpu.h). */
    .globl arch_index_nospec
    .type arch_index_nospec, @function
arch_index_nospec:
    cmp x0, x1
    csel x0, x0, xzr, lo
    hint #20
    ret
    .size arch_index_nospec, . - arch_index_nospec

    .section .note.GNU-stack, "", @progbits
