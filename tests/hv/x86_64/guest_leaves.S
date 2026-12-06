/*
 * guest_leaves.S - Real-mode guest: the CPUID leaves and the TSC a guest sees
 * (docs/kernel-services/virtualization/testing.md; roadmap C1, VIRT-2). Loaded
 * at 0x1000. Writes one character to port 0xE9 per check, its letter when the
 * check holds and '-' when it does not:
 *
 *   'M'  cpuid 0: the highest standard leaf is at most 0xD
 *   'V'  cpuid 1 ECX[5]: VMX hidden (the guest is not a hypervisor)
 *   'N'  cpuid 1 ECX[3]: MONITOR hidden
 *   'A'  cpuid 1 EBX[31:24]: initial APIC id 0 (vCPU 0)
 *   'S'  cpuid 0x80000001 ECX[2]: SVM hidden
 *   'T'  rdtsc twice: the second reading is larger
 *   'R'  rdmsr 0x10 (IA32_TSC) after them: at least the last rdtsc
 *   hlt
 */
    .code16
    .globl _start
_start:
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %ss
    movw $0x7000, %sp

    xorl %eax, %eax
    cpuid
    cmpl $0xD, %eax                    /* before %al is reused for the character */
    movb $'M', %al
    jbe 1f
    movb $'-', %al
1:  outb %al, $0xE9

    movl $1, %eax
    cpuid
    movl %ebx, %esi                    /* EBX[31:24]: the initial APIC id */
    movb $'V', %al
    testl $(1 << 5), %ecx
    jz 1f
    movb $'-', %al
1:  outb %al, $0xE9
    movb $'N', %al
    testl $(1 << 3), %ecx
    jz 1f
    movb $'-', %al
1:  outb %al, $0xE9
    movb $'A', %al
    testl $0xFF000000, %esi
    jz 1f
    movb $'-', %al
1:  outb %al, $0xE9

    movl $0x80000001, %eax
    cpuid
    movb $'S', %al
    testl $(1 << 2), %ecx
    jz 1f
    movb $'-', %al
1:  outb %al, $0xE9

    rdtsc
    movl %edx, %edi                    /* first: edi:esi */
    movl %eax, %esi
    rdtsc                              /* second: edx:eax */
    movb $'T', %bl
    cmpl %edi, %edx
    ja 2f
    jb 1f
    cmpl %esi, %eax
    ja 2f
1:  movb $'-', %bl
2:  movl %edx, %edi                    /* keep the second: edi:esi */
    movl %eax, %esi
    movb %bl, %al
    outb %al, $0xE9

    movl $0x10, %ecx
    rdmsr                              /* IA32_TSC: edx:eax */
    movb $'R', %bl
    cmpl %edi, %edx
    ja 2f
    jb 1f
    cmpl %esi, %eax
    jae 2f
1:  movb $'-', %bl
2:  movb %bl, %al
    outb %al, $0xE9
    hlt
1:  hlt
    jmp 1b
