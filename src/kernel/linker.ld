/* MrHakOS 32-bit Linker Script */
ENTRY(_start)
OUTPUT_FORMAT(elf32-i386)

PHDRS {
    sig     PT_LOAD FLAGS(4); /* R */
    text    PT_LOAD FLAGS(5); /* R + X */
    rodata  PT_LOAD FLAGS(4); /* R */
    data    PT_LOAD FLAGS(6); /* R + W */
    bss     PT_LOAD FLAGS(6); /* R + W */
}

SECTIONS {
    /* From 1 MiB: put there by GRUB, or by unpack.asm in the disk image. */
    . = 0x100000;
    __text_start = .;

    /* Put the bootloader-validated signature first in the flat binary. */
    .signature : {
        *(.signature)
    } :sig

    . = ALIGN(8);
    .multiboot : {
        *(.multiboot*)
    } :text

    . = ALIGN(16);
    .text : {
        *(.text*)
    } :text
    . = ALIGN(4096);
    __text_end = .;

    __rodata_start = .;
    .rodata : {
        *(.rodata*)
        *(.eh_frame*)
    } :rodata
    . = ALIGN(4096);
    __rodata_end = .;

    __data_start = .;
    .data : {
        *(.data*)
        *(.got*)
        *(.got.plt*)
    } :data
    __data_end = .;

    . = ALIGN(4096);
    __bss_start = .;
    .bss : {
        *(COMMON)
        *(.bss*)
    } :bss
    __bss_end = .;
    . = ALIGN(4096);
    ASSERT(__bss_end <= 0x400000, "the kernel does not fit in the pages that memory.cpp protects")

    /DISCARD/ : {
        *(.note*)
        *(.comment*)
    }
}
