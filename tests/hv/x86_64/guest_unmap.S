/*
 * guest_unmap.S - A guest that counts in one page of its memory and nothing
 * else (hv-mem-unmap): its owner takes the page away while it runs. Loaded at
 * 0x1000 and started in flat protected mode, no paging.
 */
    .code32
    .globl _start

_start:
    xorl %eax, %eax
1:  incl %eax
    movl %eax, 0x20000
    jmp 1b
