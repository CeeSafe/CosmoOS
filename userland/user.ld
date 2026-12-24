/*
 * user.ld - Static user program layout.
 *
 * Position-independent: linked at 0, loaded where the kernel likes, and
 * relocated by crt0.S before anything else runs. (A program linked at a
 * fixed address, as the Linux personality's test programs are, defines
 * USER_BASE.) The ELF and program
 * headers are part of the text segment so the loader can publish AT_PHDR,
 * which both Linux libcs and this one walk to find their own PT_TLS.
 * Three W^X segments plus the thread-local template;
 * the kernel maps each with the permissions of its program header and
 * refuses executable stacks.
 */

ENTRY(_start)

PHDRS
{
    text   PT_LOAD FILEHDR PHDRS FLAGS(5);   /* R X; carries the ELF and program headers (AT_PHDR) */
    rodata PT_LOAD FLAGS(4);   /* R   */
    data   PT_LOAD FLAGS(6);   /* RW  */
    note   PT_NOTE  FLAGS(4);  /* the CosmoOS ABI note, inside the rodata segment */
    tls    PT_TLS   FLAGS(4);  /* the thread-local template: .tdata + .tbss, a copy per thread */
    stack  PT_GNU_STACK FLAGS(6);
}

SECTIONS
{
    . = (DEFINED(USER_BASE) ? USER_BASE : 0) + SIZEOF_HEADERS;

    .text : {
        *(.text .text.*)
    } :text
    . = ALIGN(4096);

    .rodata : {
        *(.rodata .rodata.*)
    } :rodata
    .note.cosmo : {
        KEEP(*(.note.cosmo))
    } :rodata :note
    /* What crt0.S adds the load address to. */
    .rela.dyn : {
        PROVIDE_HIDDEN(__rela_start = .);
        *(.rela.dyn)
        PROVIDE_HIDDEN(__rela_end = .);
    } :rodata
    . = ALIGN(4096);

    /*
     * Thread-local storage. These two are a *template*: libc copies
     * `.tdata` and zeroes `.tbss` into per-thread storage at startup and
     * on every thread it creates (docs/audit/next-subsystem-pt-tls.md).
     * Without them a program using `__thread` does not link at all --
     * `ld.lld` refuses an STT_TLS symbol with no PT_TLS segment, which is
     * how this was discovered rather than assumed.
     *
     * They sit at the start of the data segment so the template's bytes
     * are inside a PT_LOAD libc can read, which is one of the things libc
     * checks before copying anything.
     */
    PROVIDE_HIDDEN(__relro_start = .);
    .tdata : {
        *(.tdata .tdata.*)
    } :data :tls
    .tbss : {
        *(.tbss .tbss.*)
    } :data :tls

    /* Constants that hold addresses, on pages of their own: crt0.S makes them read-only once they are relocated. */
    .data.rel.ro : {
        *(.data.rel.ro .data.rel.ro.*)
        *(.got .got.plt)
        . = ALIGN(4096);
    } :data
    PROVIDE_HIDDEN(__relro_end = .);

    .data : {
        *(.data .data.*)
    } :data
    .bss : {
        *(COMMON)
        *(.bss .bss.*)
    } :data

    /DISCARD/ : {
        *(.dynamic .dynsym .dynstr .hash .gnu.hash)
        *(.eh_frame .eh_frame_hdr)
        *(.comment)
        *(.note.GNU-stack)
    }
}
