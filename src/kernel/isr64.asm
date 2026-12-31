[bits 64]

global isr_timer
global isr_keyboard
global isr_core
global isr_stray
extern coresWoke
extern isr_timer_handler
extern isr_keyboard_handler
extern linuxTick
extern taskTick
extern linuxReturn
extern linuxKernelCr3
extern linuxStack

; The same order as in fault.cpp and linux.cpp (struct Regs).
%macro PUSH_REGS 0
    push qword 0
    push qword 32
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
    cld
%endmacro

%macro POP_REGS 0
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
    add rsp, 16
%endmacro

; A program was running, not the kernel: change to the kernel's memory and go on with
; the stack of the task, where one may wait.
%macro FROM_PROGRAM 0
    mov rax, [rel linuxKernelCr3]
    mov cr3, rax
    mov rsi, rsp
    mov rdi, [rel linuxStack]
    sub rdi, 176
    mov rsp, rdi
    mov ecx, 22
    rep movsq
%endmacro

isr_timer:
    PUSH_REGS
    test byte [rsp + 18 * 8], 3
    jnz .program
    call isr_timer_handler
    lea rdi, [rsp + 17 * 8]      ; where it was
    call taskTick
    POP_REGS
    iretq
.program:
    FROM_PROGRAM
    call isr_timer_handler
    mov rdi, rsp
    call linuxTick
    mov rdi, rsp
    jmp linuxReturn

; Another core has something for us (cores.cpp).
isr_core:
    PUSH_REGS
    test byte [rsp + 18 * 8], 3
    jnz .program
    call coresWoke
    POP_REGS
    iretq
.program:
    FROM_PROGRAM
    call coresWoke
    mov rdi, rsp
    jmp linuxReturn

isr_stray:
    iretq

isr_keyboard:
    PUSH_REGS
    test byte [rsp + 18 * 8], 3
    jnz .program
    call isr_keyboard_handler
    POP_REGS
    iretq
.program:
    FROM_PROGRAM
    call isr_keyboard_handler
    mov rdi, rsp
    jmp linuxReturn
