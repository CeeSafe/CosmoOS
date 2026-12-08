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
 * Each check prints a letter to port 0xE9; a wrong value prints 'X' and
 * halts. Expected: "abcdefgh".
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
    hlt
fail:
    say 'X'
1:  hlt
    jmp 1b
