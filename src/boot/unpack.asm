; Start of the disk images: the kernel is stored compressed, to be
; read quickly. This runs at 6 MiB, in the mode the boot sector left (MODE 32 or 64), and unpacks the kernel to 1 MiB.
; Format: LZMA, see unlzma.cpp. Made by scripts/build/pack_kernel.py.
[org 0x600000]
[bits MODE]

    dw 0x8664                   ; signature the boot sector looks for; with the
    db 0xC0                     ; next byte a harmless xchg al, al
    jmp start
    times 16 - ($ - $$) db 0x90 ; the 64-bit boot sector jumps here
start:
    cli
    cld
    in al, 0x92                 ; A20, or odd megabytes are missing
    or al, 0x02
    and al, 0xFE
    out 0x92, al
%if MODE == 64
    ; The boot sector maps 2 MiB and this; the kernel with its data needs more.
    mov dword [0x92008], 0x200083
    mov dword [0x9200C], 0
    mov dword [0x92010], 0x400083
    mov dword [0x92014], 0
    mov rax, cr3
    mov cr3, rax
%endif
    ; unpack(packed, 1 MiB, SIZE, room for its tables)
%if MODE == 64
    and rsp, -16
    mov edi, packed
    mov esi, 0x100000
    mov edx, SIZE
    mov ecx, 0x94000            ; behind the page tables
    call unpacker
%else
    push dword 0x94000
    push dword SIZE
    push dword 0x100000
    push dword packed
    call unpacker
%endif
    xor eax, eax                ; no Multiboot
    xor ebx, ebx
    xor edi, edi
    xor esi, esi
    mov ecx, ENTRY
%if MODE == 64
    jmp rcx
%else
    jmp ecx
%endif
align 16
unpacker:
    incbin UNPACKER
packed:
    incbin PACKED
    times 8 db 0                ; the unpacker looks a little ahead
