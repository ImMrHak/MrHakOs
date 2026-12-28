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
        *(.signature)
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
        *(COMMON)
        *(.bss*)
    }
    . = ALIGN(4096);
    __bss_end = .;
    ASSERT(__bss_end <= 0x400000, "programs for Linux may use everything above 4 MiB")

    /DISCARD/ : {
        *(.note*)
        *(.comment*)
    }
}