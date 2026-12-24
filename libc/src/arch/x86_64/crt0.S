/*
 * crt0.S - Program entry for CosmoOS user programs (docs/libc/design.md).
 *
 * The kernel enters at _start with the System V initial stack:
 *   rsp -> argc, argv[0..argc-1], NULL, envp[0..], NULL, auxv...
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
    xorl %ebp, %ebp
    leaq __ehdr_start(%rip), %rax
    leaq __rela_start(%rip), %rsi
    leaq __rela_end(%rip), %rdi
1:  cmpq %rdi, %rsi
    jae 3f
    cmpl $8, 8(%rsi)             /* R_X86_64_RELATIVE: the linker leaves no other kind */
    jne 2f
    movq (%rsi), %rcx            /* where, from the load address */
    movq 16(%rsi), %rdx          /* the address linked there */
    addq %rax, %rdx
    movq %rdx, (%rax, %rcx)
    addq $24, %rsi
    jmp 1b
2:  ud2
3:  leaq __relro_start(%rip), %rdi
    leaq __relro_end(%rip), %rsi
    subq %rdi, %rsi
    movl $COSMO_PROT_READ, %edx
    movl $SYS_mprotect, %eax
    syscall                      /* a filter may refuse it: the program then runs without */
    movq (%rsp), %rdi            /* argc */
    leaq 8(%rsp), %rsi           /* argv */
    leaq 16(%rsp, %rdi, 8), %rdx /* envp = argv + argc + 1 */
    andq $-16, %rsp              /* ABI: 16-byte alignment at call */
    call __libc_start
1:  jmp 1b
    .size _start, . - _start

    /* The CosmoOS ABI note: its presence selects the native personality
     * (docs/compat/linux/design.md); a static ELF without it runs as a
     * Linux program. namesz 8, descsz 4, type 1, name "CosmoOS", desc = ABI version. */
    .section .note.cosmo, "a", @note
    .balign 4
    .long 8, 4, 1
    .asciz "CosmoOS"
    .long 1

    .section .note.GNU-stack, "", @progbits
