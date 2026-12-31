; MrHakOS Multiboot2 -> x86_64 long-mode bootstrap
;
; GRUB starts Multiboot2 kernels in 32-bit protected mode. This loader brings up
; long mode with a broad identity map and jumps to the 64-bit kernel.
;
; The 64-bit kernel runs at 1 MiB. It is embedded here, above 6 MiB, instead of
; being a GRUB module: GRUB may put a module anywhere, also where the kernel goes.
; GRUB's Multiboot information is moved out of the way first.

[bits 32]

MULTIBOOT2_MAGIC equ 0xE85250D6
KERNEL64_BASE    equ 0x100000
KERNEL64_ENTRY   equ 0x100010
; GRUB's Multiboot info can sit anywhere in low memory. Copy it
; here, well above this loader, its embedded kernel, and the page tables, so the
; kernel can still read the framebuffer/cmdline tags afterwards.
MBI_SCRATCH      equ 0x00500000
WIFI_POINTER     equ MBI_SCRATCH - 16

section .multiboot align=8
multiboot2_header_start:
    dd MULTIBOOT2_MAGIC
    dd 0                                  ; protected-mode i386 architecture
    dd multiboot2_header_end - multiboot2_header_start
    dd -(MULTIBOOT2_MAGIC + 0 + (multiboot2_header_end - multiboot2_header_start))

    ; Optional framebuffer request. The size field must span the WHOLE tag
    ; (type+flags+size words plus the width/height/depth body == 20 bytes);
    ; using only the 12-byte body makes GRUB misread the depth field as the next
    ; tag and abort with "unsupported tag: 0x20".
    align 8
fb_tag_start:
    dw 5
    dw 1                                  ; optional
    dd fb_tag_end - fb_tag_start
    dd 800
    dd 600
    dd 32
fb_tag_end:

    align 8
    dw 0
    dw 0
    dd 8
multiboot2_header_end:

section .text align=16
extern image_end
global _start
_start:
    cli
    cld
    mov esp, stack_top
    mov [mb_magic_saved], eax

    ; Relocate GRUB's Multiboot info (ebx) to MBI_SCRATCH. The first dword of the
    ; info block is its total size. Done first, before the kernel is copied.
    test ebx, ebx
    jz .skip_mbi
    mov esi, ebx
    mov ecx, [ebx]                        ; total MBI size in bytes
    mov edi, MBI_SCRATCH
    rep movsb
.skip_mbi:

    ; Copy the embedded 64-bit kernel down to its link/run address.
    ; Source (this loader's .rodata, above 6 MiB) never overlaps the destination.
    mov esi, kernel64_blob
    mov edi, KERNEL64_BASE
    mov ecx, kernel64_blob_end - kernel64_blob
    rep movsb

    ; Tell the kernel where the Wi-Fi firmware is (firmware.cpp reads this).
    mov dword [WIFI_POINTER], 0x4B505746  ; "FWPK"
    mov dword [WIFI_POINTER + 4], wifi_pack
    mov dword [WIFI_POINTER + 8], image_end ; that and the page tables stay in use

    call setup_page_tables

    lgdt [gdt64_ptr]

    ; Enable PAE.
    mov eax, cr4
    or eax, 1 << 5
    mov cr4, eax

    ; Load PML4.
    mov eax, pml4
    mov cr3, eax

    ; Enable long mode in EFER.
    mov ecx, 0xC0000080
    rdmsr
    or eax, 1 << 8
    wrmsr

    ; Enable paging + protected mode.
    mov eax, cr0
    or eax, (1 << 31) | 1
    mov cr0, eax

    jmp 0x08:long_mode_entry

setup_page_tables:
    ; Clear PML4, PDPT and 16 page directories.
    mov edi, pml4
    xor eax, eax
    mov ecx, (4096 * 18) / 4
    rep stosd

    mov dword [pml4 + 0], pdpt + 0x003
    mov dword [pml4 + 4], 0

    ; Map first 16 GiB using 2 MiB pages: enough for most UEFI GOP framebuffers.
    xor ebx, ebx                            ; PDPT index / GiB index
.next_pdpt:
    cmp ebx, 16
    jae .done_tables
    mov eax, ebx
    shl eax, 12
    add eax, pd0
    or eax, 0x003
    mov [pdpt + ebx * 8], eax
    mov dword [pdpt + ebx * 8 + 4], 0

    ; Fill one page directory with 512 2MiB mappings.
    mov edi, ebx
    shl edi, 12
    add edi, pd0
    xor ecx, ecx
.next_pde:
    mov eax, ebx
    shl eax, 30                             ; low32(base) = GiB index * 1GiB
    mov edx, ecx
    shl edx, 21                             ; + PDE index * 2MiB
    add eax, edx
    or eax, 0x083                           ; present | rw | huge 2MiB
    mov [edi + ecx * 8], eax
    mov eax, ebx
    shr eax, 2                              ; high32(base) for every 4 GiB
    mov [edi + ecx * 8 + 4], eax
    inc ecx
    cmp ecx, 512
    jne .next_pde

    inc ebx
    jmp .next_pdpt
.done_tables:
    ret

[bits 64]
long_mode_entry:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov rsp, long_stack_top
    ; kernel_main(mb_magic, mb_info): magic in EDI, relocated info in ESI.
    mov edi, [mb_magic_saved]
    mov esi, MBI_SCRATCH
    mov rax, KERNEL64_ENTRY
    jmp rax

section .rodata align=16
gdt64:
    dq 0
    dq 0x00af9a000000ffff                   ; 64-bit code
    dq 0x00af92000000ffff                   ; data
gdt64_end:
gdt64_ptr:
    dw gdt64_end - gdt64 - 1
    dd gdt64

; The 64-bit kernel image, embedded so it always lives high with this loader
; regardless of where (or whether) GRUB would have placed it as a module.
align 16
global kernel64_blob
kernel64_blob:
%ifndef KERNEL64_BIN
%define KERNEL64_BIN "bin/kernel64.bin"
%endif
    incbin KERNEL64_BIN
kernel64_blob_end:

; Firmware for the Wi-Fi card, made by scripts/build/pack_wifi.py. Empty unless
; `make wifi-firmware` was run.
align 16
wifi_pack:
%ifdef WIFI_PACK
    incbin WIFI_PACK
%else
    times 64 db 0
%endif

section .bss align=4096
pml4:  resb 4096
pdpt:  resb 4096
pd0:   resb 4096 * 16

align 16
mb_magic_saved: resd 1

align 16
stack_bottom: resb 16384
stack_top:
long_stack_bottom: resb 16384
long_stack_top:
