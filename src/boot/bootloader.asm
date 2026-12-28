; MrHakOS Bootloader - FINAL CORRECTED VERSION

[org 0x7c00]
[bits 16]

%ifndef KERNEL_SECTORS
%define KERNEL_SECTORS 64
%endif

main:
    ; --- Step 1: Set up a safe stack and store the boot drive number ---
    mov ax, 0x9000
    mov ss, ax
    mov sp, 0xFFFF
    mov [BOOT_DRIVE], dl

    ; --- Step 2: Print welcome messages ---
    mov si, MSG_LOADING
    call print
    mov si, MSG_DISKLOAD
    call print
    
    ; --- Step 3: Reset the disk system for reliability ---
    xor ax, ax
    mov dl, [BOOT_DRIVE]
    int 0x13
    jc disk_error
    
    ; --- Step 4: Load the kernel from disk (the main operation) ---
    ; Load the kernel through INT 13h extensions, so the same image can boot as an
    ; IDE hard disk: 64 sectors at a time to 0x10000, from where INT 15h moves them
    ; to 6 MiB. From the end to the start, so that the first piece stays at 0x10000
    ; too, where the kernel looks for it (spoof.cpp).
    mov bx, KERNEL_SECTORS / 64 - 1
.load_loop:
    mov ax, bx
    shl ax, 6
    inc ax
    mov [DAP_LBA], ax
    mov si, DAP
    mov dl, [BOOT_DRIVE]
    mov ah, 0x42
    push bx
    int 0x13
    pop bx
    jc disk_error
    mov ax, bx                  ; 0x600000 + bx * 32 KiB
    shr ax, 1
    add al, 0x60
    mov [MOVE_TO + 2], al
    mov ax, bx
    shl ax, 15
    mov [MOVE_TO], ax
    push ds
    pop es
    mov si, MOVE
    mov cx, 0x4000
    mov ah, 0x87
    push bx
    int 0x15
    pop bx
    jc disk_error
    dec bx
    jns .load_loop
    mov ax, 0x1000
    mov es, ax
    
.read_success:
    ; --- Step 5: Verify that the loaded data is a valid kernel ---
    
    mov ax, [es:0] ; Check the signature at the start of the loaded data
    cmp ax, 0x8664
    jne kernel_error
    
.sig_ok:
    ; --- Step 6: All checks passed. Prepare for Protected Mode. ---
    mov si, MSG_SUCCESS
    call print
    
    cli                     ; Disable interrupts to prevent triple faults
    lgdt [gdt_descriptor]   ; Load the GDT
    lidt [idt_descriptor]   ; CRITICAL: Load an empty IDT to stabilize the system
    
    ; --- Step 7: Enable Protected Mode and jump to the kernel ---
    mov eax, cr0
    or eax, 0x1
    mov cr0, eax
    
    jmp CODE_SEG:enter_pm

[bits 32]
enter_pm:
    ; We are now in 32-bit Protected Mode.
    ; Set up all segment registers for a flat memory model
    mov ax, DATA_SEG
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; Set up the final stack and jump to the kernel entry point
    mov esp, 0x9FFFF
    jmp 0x600000

; --- Procedures & Data ---
print:
    mov ah, 0x0e
.loop:
    lodsb
    or al, al
    jz .done
    int 0x10
    jmp .loop
.done:
    ret

disk_error:
    mov si, MSG_ERROR
    call print
    jmp $

kernel_error:
    mov si, MSG_KERNEL_ERROR
    call print
    jmp $

BOOT_DRIVE db 0

DAP:
    db 0x10, 0x00               ; size of this packet
    dw 64                       ; sectors
    dw 0, 0x1000                ; to 1000:0000
DAP_LBA:
    dq 1
MOVE:                           ; for INT 15h, function 87h: a GDT with source and target
    times 16 db 0
    dw 0xFFFF, 0x0000
    db 0x01, 0x93, 0, 0
    dw 0xFFFF
MOVE_TO:
    dw 0
    db 0x60, 0x93, 0, 0
    times 16 db 0

; GDT - Using simplified but effective definitions
gdt_start:
    dd 0, 0                         ; Null Descriptor
gdt_code:
    dw 0xFFFF, 0, 0x9A00, 0x00CF    ; 4GB Code Segment
gdt_data:
    dw 0xFFFF, 0, 0x9200, 0x00CF    ; 4GB Data Segment
gdt_end:

gdt_descriptor:
    dw gdt_end - gdt_start - 1
    dd gdt_start

; An empty but valid IDT is crucial to prevent reboots
idt_descriptor:
    dw 0 ; Size = 0
    dd 0 ; Address = 0

; Segment Selectors
CODE_SEG equ gdt_code - gdt_start   ; Should be 0x08
DATA_SEG equ gdt_data - gdt_start   ; Should be 0x10

; Messages
MSG_LOADING db 'MRHAKOS', 0x0D, 0x0A, 0
MSG_DISKLOAD db 'Loading', 0
MSG_SUCCESS  db ' OK', 0x0D, 0x0A, 0
MSG_ERROR   db 'DISK ERROR!', 0
MSG_KERNEL_ERROR db 'BAD KERNEL!', 0

; Boot signature
times 510 - ($ - $$) db 0
dw 0xAA55