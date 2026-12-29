/* Linked exclusively with the published runtime ABI. XIP text + initialized and zero RAM. */
ENTRY(xt_entry)
MEMORY {
    ROM (rx) : ORIGIN = XT_START + 64, LENGTH = XT_LENGTH - 64
    DATA (rw) : ORIGIN = XT_RAM, LENGTH = XT_RAM_BYTES
}
SECTIONS {
    .text : {
        KEEP(*(.text.xt_entry))
        *(.text .text.* .gnu.linkonce.t.*)
        *(.rodata .rodata.* .gnu.linkonce.r.*)
        *(.ARM.extab*)
        . = ALIGN(4);
    } > ROM
    .ARM.exidx : { __exidx_start = .; *(.ARM.exidx*) __exidx_end = .; } > ROM
    .data : {
        __data_begin = .;
        *(.data .data.* .gnu.linkonce.d.* .sdata .sdata.*)
        . = ALIGN(4);
        __data_end = .;
    } > DATA AT> ROM
    __data_load = LOADADDR(.data);
    .bss (NOLOAD) : {
        __bss_begin = .;
        *(.bss .bss.* .sbss .sbss.* COMMON)
        . = ALIGN(8);
        __bss_end = .;
    } > DATA
    .unsupported : {
        *(.preinit_array* .init_array* .fini_array* .ctors* .dtors* .got* .plt* .tdata* .tbss*)
    } > DATA
    ASSERT(SIZEOF(.unsupported) == 0, "Application constructors, GOT, PLT and TLS not supported")
    ASSERT(xt_entry == ORIGIN(ROM), "The application entry must be first")
    /DISCARD/ : { *(.comment .note* .eh_frame*) }
}
