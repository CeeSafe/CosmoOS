/*
 * guest_changes.S - A guest whose changed pages its owner logs (backlog VIRT-4,
 * hv-mem-changes: SYS_vm_mem_changes). Loaded at 0x1000 and started in flat
 * protected mode, no paging. An OUT to port 0x80 ends each part; the test
 * starts the log after part 1, and takes and checks the set after each other.
 *
 *   1. writes 0x20000 and 0x21000, before there is a log
 *   2. writes 0x22000, reads 0x23000, writes across 0x24FFE-0x25001, pushes to
 *      its stack at 0x7FFC, and clears 0x26000-0x27FFF
 *   3. writes 0x22000, and does INT 0x40, whose push is the first write to
 *      the stack's page; how often its handler ran goes to 0x22004
 *   4. does INT3 the same way, its count to 0x2A008 at the end; writes 0x2A000, which the owner made read-only: the owner's exit; the
 *      owner makes it writable and answers, and the guest writes it again
 *   5. writes 0x22000, the log having ended
 *   6. writes a counter to pseudo-random doublewords of 0x40000-0xBFFFF, and
 *      goes on until its owner stops it
 */
    .code32
    .globl _start

.macro part n
    movb $\n, %al
    outb %al, $0x80
.endm

_start:
    movl $0x11111111, 0x20000
    movl $0x11111111, 0x21000
    part 1

    movl $0x22222222, 0x22000
    movl 0x23000, %eax
    movl $0x33333333, 0x24FFE
    pushl $0x44444444
    popl %eax
    cld
    movl $0x26000, %edi
    movl $0x800, %ecx
    movl $0x55555555, %eax
    rep stosl
    part 2

    movl $0x66666666, 0x22000
    lgdtl gdtr
    lidtl idtr
    xorl %ecx, %ecx
    int $0x40
    movl %ecx, 0x22004
    part 3

    xorl %ecx, %ecx
    int3

    movl $0x77777777, 0x2A000
    movl $0x88888888, 0x2A004
    movl %ecx, 0x2A008
    part 4

    movl $0x99999999, 0x22000
    part 5

    movl $0x2545F491, %ebx              /* xorshift32 */
    movl $1, %esi
1:  movl %ebx, %eax
    shll $13, %eax
    xorl %eax, %ebx
    movl %ebx, %eax
    shrl $17, %eax
    xorl %eax, %ebx
    movl %ebx, %eax
    shll $5, %eax
    xorl %eax, %ebx
    movl %ebx, %eax
    andl $0x7FFFC, %eax
    movl %esi, 0x40000(%eax)
    incl %esi
    jmp 1b

handler:
    incl %ecx
    iretl

    .balign 8
gdt:                                    /* accessed already: loading CS writes nothing */
    .quad 0
    .quad 0x00CF9B000000FFFF
    .quad 0x00CF93000000FFFF
gdtr:
    .word 23
    .long gdt
    .balign 8
idt:                                    /* every vector to `handler`, which is below 64 KiB */
    .rept 0x41
    .word handler, 0x8, 0x8E00, 0
    .endr
idtr:
    .word 0x41 * 8 - 1
    .long idt
