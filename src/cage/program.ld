/* The browser's own program: scripts/build/pack_cage.py makes one flat piece of it, and
   src/cage/cage.cpp puts that anywhere in memory. */
ENTRY(cageStart)
SECTIONS
{
    . = 0;
    .text : { *(.text .text.*) }
    . = ALIGN(4096);
    cageCodeEnd = .;
    .rodata : { *(.rodata .rodata.*) }
    .rela.dyn : { *(.rela .rela.*) }
    . = ALIGN(4096);
    cageConstEnd = .;
    .data : { *(.data .data.*) *(.got .got.*) }
    cageFileEnd = .;
    .bss : { *(.bss .bss.*) *(COMMON) }
    . = ALIGN(4096);
    cageEnd = .;
    /DISCARD/ : { *(.comment .note* .eh_frame* .llvm* .dynamic .dynsym .dynstr .hash .gnu.hash .interp) }
}
