/* 128 KiB DEV0 cartridge at 0x1F000000: 256-byte header, entry code, payload. */
OUTPUT_ARCH(mips)
ENTRY(dl_cartridge_preboot)

PHDRS {
    cart PT_LOAD FLAGS(5);
}

SECTIONS {
    . = 0x1f000000;
    .dev0_header : { KEEP(*(.dev0_header)) } :cart
    ASSERT(SIZEOF(.dev0_header) == 0x100, "incorrect DEV0 header size")
    .text : { KEEP(*(.cartridge_entry)) *(.text .text.*) } :cart
    .rodata : { *(.rodata .rodata.*) } :cart
    .payload : { KEEP(*(.rom_payload)) } :cart
    ASSERT(. <= 0x1f020000, "cartridge exceeds 128 KiB")
    /DISCARD/ : { *(.comment .note.* .pdr .reginfo .MIPS.abiflags .eh_frame .eh_frame_hdr) }
}
