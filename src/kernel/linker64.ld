/* MrHakOS 64-bit Linker Script */
ENTRY(_start)
OUTPUT_FORMAT(elf64-x86-64)

SECTIONS {
    /* From 1 MiB up to the copy of the boot information at 5 MiB. */
    . = 0x100000;

    /* The signature shares the first code page, so count it as text: that page
       must be mapped read-only + executable like the rest of the code. */
    __text_start = .;
    .signature : {
        KEEP(*(.signature))
    }

    .text : ALIGN(8) {
        *(.text*)
    }
    . = ALIGN(4096);
    __text_end = .;

    __rodata_start = .;
    .rodata : ALIGN(8) {
        *(.rodata*)
    }
    /* Page-align .data so no page mixes read-only and writable contents. */
    . = ALIGN(4096);
    __rodata_end = .;

    __data_start = .;
    .data : ALIGN(8) {
        *(.init_array*)
        *(.data*)
    }
    __data_end = .;

    /* Zeroed by entry64.asm. */
    . = ALIGN(4096);
    __bss_start = .;
    .bss : ALIGN(8) {
        *(.bss.low*)
        __low_end = .;
        *(COMMON)
        *(.bss*)
    }
    . = ALIGN(4096);
    __bss_end = .;
    ASSERT(__low_end <= 0x400000, "programs for Linux use everything above 4 MiB; the way into the kernel has to stay below")
    ASSERT(__bss_end <= 0x4F0000, "the boot information starts at 5 MiB")

    /DISCARD/ : {
        *(.note*)
        *(.comment*)
    }
}