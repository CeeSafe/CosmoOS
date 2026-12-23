/*
 * guest_leaves.S - Real-mode guest: the CPUID leaves and the TSC a guest sees
 * (docs/kernel-services/virtualization/testing.md; roadmap C1, VIRT-2). Loaded
 * at 0x1000. Writes one character to port 0xE9 per check, its letter when the
 * check holds and '-' when it does not:
 *
 *   'M'  cpuid 0: the highest standard leaf is at most 0xD, or is 0x15
 *   'V'  cpuid 1 ECX[5]: VMX hidden (the guest is not a hypervisor)
 *   'N'  cpuid 1 ECX[3]: MONITOR hidden
 *   'A'  cpuid 1 EBX[31:24]: initial APIC id 0 (vCPU 0)
 *   'S'  cpuid 0x80000001 ECX[2]: SVM hidden
 *   'F'  cpuid 0 says 0x15, the TSC's rate (cpuid.cee's statesTsc): leaf 0x14 is empty; leaf 0x15 has a denominator,
 *        a numerator of at most 4294, a crystal of 1 GHz and EDX 0; the crystal is the local APIC timer's rate as the
 *        Hyper-V interface states it (MSR 0x40000023); and 1000000 x numerator / denominator, which is how Linux
 *        takes the leaf, is within 1 in 4096 of the kHz that interface states for the TSC (MSR 0x40000022).
 *        'f' when cpuid 0 says less: the guest is not told the rate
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
    movl %eax, %ebp                    /* the highest standard leaf, kept for 'F' */
    cmpl $0xD, %eax                    /* before %al is reused for the character */
    movb $'M', %al
    jbe 1f
    cmpl $0x15, %ebp
    je 1f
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

    movl $'f', %edi                    /* the character */
    cmpl $0x15, %ebp
    jne 3f
    movl $'-', %edi
    movl $0x14, %eax
    xorl %ecx, %ecx
    cpuid
    orl %ebx, %eax
    orl %ecx, %eax
    orl %edx, %eax
    jnz 3f                             /* leaf 0x14 is not empty */
    movl $0x15, %eax
    xorl %ecx, %ecx
    cpuid
    testl %eax, %eax
    jz 3f
    testl %ebx, %ebx
    jz 3f
    cmpl $4294, %ebx
    ja 3f
    cmpl $1000000000, %ecx
    jne 3f
    testl %edx, %edx
    jnz 3f
    movl %eax, %esi                    /* the denominator */
    movl $1000000, %eax
    mull %ebx                          /* at most 4294000000: EDX is 0 */
    divl %esi
    movl %eax, %ebp                    /* the leaf's kHz */
    movl $0x40000023, %ecx
    rdmsr                              /* the local APIC timer's Hz */
    cmpl $1000000000, %eax
    jne 3f
    testl %edx, %edx
    jnz 3f
    movl $0x40000022, %ecx
    rdmsr                              /* the TSC's Hz: edx:eax */
    movl $1000, %ecx
    divl %ecx                          /* its kHz */
    movl %eax, %ecx
    shrl $12, %ecx                     /* the most they may differ by */
    subl %ebp, %eax
    jae 4f
    negl %eax
4:  cmpl %ecx, %eax
    ja 3f
    movl $'F', %edi
3:  movl %edi, %eax
    outb %al, $0xE9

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
