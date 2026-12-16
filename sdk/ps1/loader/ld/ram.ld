/* RAM image at psx_load with its stack top at psx_stack (--defsym). */
OUTPUT_ARCH(mips)
ENTRY(_dl_start)

PHDRS {
    image PT_LOAD FLAGS(7);
}

SECTIONS {
    . = psx_load;
    .text : {
        KEEP(*(.entry))
        *(.text .text.*)
    } :image
    .rodata : { *(.rodata .rodata.*) } :image
    .data : { *(.data .data.* .sdata .sdata.*) } :image
    .bss (NOLOAD) : ALIGN(4) {
        __dl_bss_start = .;
        *(.bss .bss.* .sbss .sbss.* COMMON)
        . = ALIGN(4);
        __dl_bss_end = .;
    } :image
    __dl_stack_top = psx_stack;
    ASSERT(__dl_bss_end + 4096 <= __dl_stack_top, "no room for PS1 stack")
    /DISCARD/ : { *(.comment .note.* .pdr .reginfo .MIPS.abiflags .eh_frame .eh_frame_hdr) }
}
