; The first instructions of another core. cores.cpp copies this into a page below 1 MB and
; fills in the numbers at its end. A core begins in the 16-bit mode of 1978 and goes
; straight to 64 bits.
section .rodata
global wakeCode
global wakeEnd
global wakeNumbers
[bits 16]
wakeCode:
    cli
    cld
    mov ax, cs
    mov ds, ax
    lgdt [wakeTable - wakeCode]
    mov eax, 0x20                       ; PAE
    mov cr4, eax
    mov eax, [wakeNumbers - wakeCode]   ; page tables that show the first gigabyte as it is
    mov cr3, eax
    mov ecx, 0xC0000080                 ; EFER: long mode, no-execute
    rdmsr
    or eax, [wakeNumbers - wakeCode + 4]
    wrmsr
    mov eax, 0x80000011                 ; paging and protection at once
    mov cr0, eax
    jmp dword far [wakeJump - wakeCode]
[bits 64]
wake64:
    mov ax, 16
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov rsp, [rel wakeNumbers + 8]
    mov rdi, [rel wakeNumbers + 16]
    mov rax, [rel wakeNumbers + 24]
    call rax
.stay:
    cli
    hlt
    jmp .stay
align 8
wakeGdt:
    dq 0
    dq 0x00AF9A000000FFFF
    dq 0x00CF92000000FFFF
global wakeTable
wakeTable:                              ; size and place: the place is filled in
    dw 23
    dd wakeGdt - wakeCode
global wakeJump
wakeJump:
    dd wake64 - wakeCode
    dw 8
align 8
wakeNumbers:                            ; page tables, bits for EFER, stack, argument, where to go on
    dd 0, 0
    dq 0, 0, 0
wakeEnd:
