/*
 * crt0.S - Program entry for CosmoOS user programs on AArch64 (docs/libc/design.md).
 *
 * The kernel enters at _start with the System V initial stack:
 *   sp -> argc, argv[0..argc-1], NULL, envp[0..], NULL, auxv...
 * and every general register zero. The program is linked at 0 and loaded
 * anywhere (user.ld): the load address is first added to every address in
 * it, and what is constant from then on made read-only. Then
 * __libc_start(argc, argv, envp) sets up the library, calls main and exits
 * with its return value.
 */

/* uapi/cosmo/syscall.h, which is C */
#define SYS_mprotect 93
#define COSMO_PROT_READ 1

    .hidden __ehdr_start
    .hidden __rela_start
    .hidden __rela_end
    .hidden __relro_start
    .hidden __relro_end
    .section .text, "ax", @progbits
    .globl _start
    .type _start, @function
_start:
    mov x29, xzr
    mov x30, xzr
    adrp x0, __ehdr_start
    add x0, x0, :lo12:__ehdr_start
    adrp x1, __rela_start
    add x1, x1, :lo12:__rela_start
    adrp x2, __rela_end
    add x2, x2, :lo12:__rela_end
1:  cmp x1, x2
    b.hs 3f
    ldp x3, x4, [x1]             /* where, from the load address; the kind */
    cmp x4, #1027                /* R_AARCH64_RELATIVE: the linker leaves no other kind */
    b.ne 2f
    ldr x5, [x1, #16]            /* the address linked there */
    add x5, x5, x0
    str x5, [x0, x3]
    add x1, x1, #24
    b 1b
2:  udf #0
3:  adrp x0, __relro_start
    add x0, x0, :lo12:__relro_start
    adrp x1, __relro_end
    add x1, x1, :lo12:__relro_end
    sub x1, x1, x0
    mov x2, #COSMO_PROT_READ
    mov x8, #SYS_mprotect
    svc #0                       /* a filter may refuse it: the program then runs without */
    ldr x0, [sp]                 /* argc */
    add x1, sp, #8               /* argv */
    add x2, x1, x0, lsl #3
    add x2, x2, #8               /* envp = argv + argc + 1 */
    mov x9, sp
    and x9, x9, #-16
    mov sp, x9
    bl __libc_start
1:  b 1b
    .size _start, . - _start

    /* The CosmoOS ABI note: its presence selects the native personality
     * (docs/compat/linux/design.md). namesz 8, descsz 4, type 1, name "CosmoOS", desc = ABI version. */
    .section .note.cosmo, "a", @note
    .balign 4
    .long 8, 4, 1
    .asciz "CosmoOS"
    .long 1

    .section .note.GNU-stack, "", @progbits
