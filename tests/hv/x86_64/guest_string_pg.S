/*
 * guest_string_pg.S - A 32-bit guest with paging on: OUTS from an address
 * only its paging maps (roadmap C1, VIRT-2). Loaded at 0x1000; the test
 * starts it in flat protected mode (CR0 = PE|ET, 32-bit segments).
 *
 * Its page directory at 0x3000 maps linear 0-4 MiB and 4-8 MiB both onto
 * guest-physical 0 (4 MiB pages, CR4.PSE). The guest has 1 MiB of memory, so
 * `rep outsb` from linear 0x400000 + msg prints "PAGE" only when the
 * string I/O walks the guest's page tables.
 */
    .code32
    .globl _start
_start:
    movl $0x00000083, 0x3000            /* PDE 0: 4 MiB at 0, present, writable, PS */
    movl $0x00000083, 0x3004            /* PDE 1: linear 4-8 MiB onto 0 as well */
    movl %cr4, %eax
    orl $0x10, %eax                     /* PSE */
    movl %eax, %cr4
    movl $0x3000, %eax
    movl %eax, %cr3
    movl %cr0, %eax
    orl $0x80000000, %eax               /* PG */
    movl %eax, %cr0
    cld
    movl $(0x400000 + msg), %esi
    movl $4, %ecx
    movw $0xE9, %dx
    rep outsb
    hlt
1:  hlt
    jmp 1b

msg:
    .ascii "PAGE"
