/* MrHakOS 32-bit Multiboot2 long-mode bootstrap linker */
ENTRY(_start)
OUTPUT_FORMAT(elf32-i386)

SECTIONS {
    /* Clear of the 64-bit kernel (1-5 MiB) and MBI_SCRATCH (5 MiB): the
       page tables in this image stay live after the jump. */
    . = 0x600000;

    .multiboot : ALIGN(8) {
        *(.multiboot*)
    }

    .text : ALIGN(16) {
        *(.text*)
    }

    .rodata : ALIGN(8) {
        *(.rodata*)
    }

    .data : ALIGN(16) {
        *(.data*)
    }

    .bss : ALIGN(4096) {
        *(COMMON)
        *(.bss*)
    }
    image_end = .;          /* the kernel's free memory starts after this */

    /DISCARD/ : {
        *(.note*)
        *(.comment*)
    }
}
