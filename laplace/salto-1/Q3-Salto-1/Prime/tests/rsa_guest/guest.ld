ENTRY(guest_start)
SECTIONS {
    . = 0x10000;
    .image : { *(.text.start) *(.text*) *(.rodata*) }
    /DISCARD/ : { *(.eh_frame*) *(.comment) *(.note*) }
}
