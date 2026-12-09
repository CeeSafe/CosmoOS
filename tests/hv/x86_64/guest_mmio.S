/*
 * guest_mmio.S - A 32-bit guest with paging on whose MMIO the kernel decodes
 * (roadmap 2.0 VM4, hv-guest-mmio). Loaded at 0x1000; the test starts it in
 * flat protected mode (CR0 = PE|ET, 32-bit segments).
 *
 * Its page directory at 0x3000 maps linear 0-4 MiB and 4-8 MiB onto
 * guest-physical 0 (4 MiB pages), 0x10000000 and 0x20000000 onto
 * themselves; the accesses run from linear 0x400000 + paged, so each
 * instruction is fetched through the guest's paging. Guest-physical
 * 0x10000000 is the test's kernel device (reads give 0xF1E2D3C4B5A69788,
 * writes are recorded); 0x20000000 is no device's, so the owner gets it.
 *
 * Then it enters long mode (PAE tables at 0x9000-0xB000, identity 2 MiB
 * pages for 0, 0x10000000 and 0x20000000; EFER.LME; a 64-bit code
 * segment) and does the same through r8-r15, which only REX names: each
 * of the eight loaded from the device at every width and by MOVZX and
 * MOVSX (r12d as Linux reads the HPET's ID, `44 8b 20`), two writes
 * from r14 and r10w, a read of the owner's into r12d (answered
 * 0x80862001) and a write of r13d to it (VIRT-13: VMX dropped r8-r15).
 *
 * Each check prints a letter to port 0xE9; a wrong value prints 'X' (in
 * long mode 'Y') and halts. Expected: "abcdefghijklmnopqrs".
 */
    .code32
    .globl _start
_start:
    movl $0x00000083, 0x3000            /* PDE 0: 4 MiB at 0 */
    movl $0x00000083, 0x3004            /* PDE 1: linear 4-8 MiB onto 0 as well */
    movl $0x10000083, 0x3100            /* PDE 64: 0x10000000, the kernel device */
    movl $0x20000083, 0x3200            /* PDE 128: 0x20000000, the owner's */
    movl %cr4, %eax
    orl $0x10, %eax                     /* PSE */
    movl %eax, %cr4
    movl $0x3000, %eax
    movl %eax, %cr3
    movl %cr0, %eax
    orl $0x80000000, %eax               /* PG */
    movl %eax, %cr0
    movl $(0x400000 + paged), %eax
    jmp *%eax

.macro say ch
    movb $\ch, %al
    outb %al, $0xE9
.endm

.macro expect reg, val, ch
    cmpl $\val, \reg
    jne fail
    say \ch
.endm

paged:
    movl $0x12345678, %eax
    movl %eax, 0x10000000               /* 89: a register's write, recorded by the device */
    movb $0x5A, 0x10000001              /* C6: an immediate's */
    movl 0x10000000, %ebx               /* 8B */
    expect %ebx, 0xB5A69788, 'a'
    movl $0xFFFFFFFF, %ecx
    movw 0x10000000, %cx                /* 66 8B: the upper half kept */
    expect %ecx, 0xFFFF9788, 'b'
    movl $0x11111111, %edx
    movb 0x10000000, %dh                /* 8A into DH: bits 15:8 */
    expect %edx, 0x11118811, 'c'
    movsbl 0x10000000, %esi             /* 0F BE */
    expect %esi, 0xFFFFFF88, 'd'
    movzwl 0x10000000, %edi             /* 0F B7 */
    expect %edi, 0x00009788, 'e'
    movl 0x20000000, %eax               /* A1: the owner answers 0xCAFEF00D */
    expect %eax, 0xCAFEF00D, 'f'
    movw $0xBEEF, 0x20000004            /* 66 C7: the owner sees size 2, 0xBEEF */
    say 'g'
    orl $1, 0x20000008                  /* 83 /1: not decoded; the owner skips it (7 bytes) */
    say 'h'

    /* To long mode, from the identity copy of this code (linear 0-4 MiB
     * maps physical 0 as 4-8 MiB does), so turning paging off keeps the
     * next instruction where it is. */
    movl $to_long, %eax
    jmp *%eax
to_long:
    movl %cr0, %eax
    andl $0x7FFFFFFF, %eax
    movl %eax, %cr0                     /* paging off */
    movl $0x9000, %edi                  /* the three tables, zeroed */
    xorl %eax, %eax
    movl $(3 * 4096 / 4), %ecx
    rep stosl
    movl $0xA003, 0x9000                /* PML4[0]: the PDPT */
    movl $0xB003, 0xA000                /* PDPT[0]: the PD of the first GiB */
    movl $0x00000083, 0xB000            /* PD[0]: 2 MiB at 0 */
    movl $0x10000083, 0xB400            /* PD[0x80]: 0x10000000, the kernel device */
    movl $0x20000083, 0xB800            /* PD[0x100]: 0x20000000, the owner's */
    movl %cr4, %eax
    orl $0x20, %eax                     /* PAE */
    movl %eax, %cr4
    movl $0x9000, %eax
    movl %eax, %cr3
    movl $0xC0000080, %ecx              /* EFER.LME */
    rdmsr
    orl $0x100, %eax
    wrmsr
    movl %cr0, %eax
    orl $0x80000000, %eax
    movl %eax, %cr0                     /* paging on: long mode, still 32-bit code */
    lgdt gdtr64
    ljmp $0x18, $long64

fail:
    say 'X'
1:  hlt
    jmp 1b

    .p2align 3
gdt64:
    .quad 0
    .quad 0x00CF9A000000FFFF            /* 0x08: 32-bit code */
    .quad 0x00CF92000000FFFF            /* 0x10: data */
    .quad 0x00AF9A000000FFFF            /* 0x18: 64-bit code */
gdtr64:
    .word gdtr64 - gdt64 - 1
    .long gdt64

    .code64
/* rax is the device's address below, as Linux's `44 8b 20` has it: the
 * letter goes out through AL with rax kept (the stack is identity-mapped
 * RAM under 0x8000). */
.macro say64 ch
    pushq %rax
    movb $\ch, %al
    outb %al, $0xE9
    popq %rax
.endm

.macro expect64 reg, val, ch
    movabsq $\val, %rcx
    cmpq %rcx, \reg
    jne fail64
    say64 \ch
.endm

long64:
    movl $0x10000000, %eax              /* the device; reads give 0xF1E2D3C4B5A69788 */
    movq $-1, %r8
    movl (%rax), %r8d                   /* 44 8b 00: a 32-bit load clears the upper half */
    expect64 %r8, 0x00000000B5A69788, 'i'
    movabsq $0x1111111111111111, %r9
    movw (%rax), %r9w                   /* 66 44 8b 08: the rest kept */
    expect64 %r9, 0x1111111111119788, 'j'
    movabsq $0x2222222222222222, %r10
    movb (%rax), %r10b                  /* 44 8a 10 */
    expect64 %r10, 0x2222222222222288, 'k'
    xorl %r11d, %r11d
    movq (%rax), %r11                   /* 4c 8b 18 */
    expect64 %r11, 0xF1E2D3C4B5A69788, 'l'
    movabsq $0x3333333333333333, %r12
    movl (%rax), %r12d                  /* 44 8b 20: Linux's HPET ID read */
    expect64 %r12, 0x00000000B5A69788, 'm'
    movq $-1, %r13
    movzwl (%rax), %r13d                /* 44 0f b7 28 */
    expect64 %r13, 0x0000000000009788, 'n'
    xorl %r14d, %r14d
    movsbq (%rax), %r14                 /* 4c 0f be 30 */
    expect64 %r14, 0xFFFFFFFFFFFFFF88, 'o'
    xorl %r15d, %r15d
    movq 8(%rax), %r15                  /* 4c 8b 78 08 */
    expect64 %r15, 0xF1E2D3C4B5A69788, 'p'
    movabsq $0x0123456789ABCDEF, %r14
    movq %r14, 16(%rax)                 /* 4c 89 70 10: recorded, size 8 */
    movl $0x7A5B, %r10d
    movw %r10w, 24(%rax)                /* 66 44 89 50 18: recorded, size 2 */
    say64 'q'
    movl $0x20000000, %ebx              /* the owner's */
    movabsq $0x4444444444444444, %r12
    movl 0x10(%rbx), %r12d              /* 44 8b 63 10: the owner answers 0x80862001 */
    expect64 %r12, 0x0000000080862001, 'r'
    movl $0x13579BDF, %r13d
    movl %r13d, 0x14(%rbx)              /* 44 89 6b 14: the owner sees size 4, 0x13579BDF */
    say64 's'
    hlt
fail64:
    say 'Y'
2:  hlt
    jmp 2b
