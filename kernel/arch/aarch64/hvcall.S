/*
 * hvcall.S - What drivers/vmbus/vmbus.cee calls, on AArch64: stubs (DRV-20). VMBus is driven on x86-64 only
 * (kernel/arch/x86_64/hvcall.S); here hv_cpuid answers zeros, so vmbus_init finds no Hyper-V and calls nothing else.
 */

    .text
    .globl hv_cpuid
    .type hv_cpuid, %function
hv_cpuid:
    stp xzr, xzr, [x1]
    ret
    .size hv_cpuid, . - hv_cpuid

    .globl hv_rdmsr
    .type hv_rdmsr, %function
    .globl hv_hypercall
    .type hv_hypercall, %function
    .globl hv_hypercall_page
    .type hv_hypercall_page, %function
hv_rdmsr:
hv_hypercall:
hv_hypercall_page:
    mov x0, #0
    ret
    .size hv_rdmsr, . - hv_rdmsr

    .globl hv_wrmsr
    .type hv_wrmsr, %function
hv_wrmsr:
    ret
    .size hv_wrmsr, . - hv_wrmsr

    .section .note.GNU-stack, "", %progbits
