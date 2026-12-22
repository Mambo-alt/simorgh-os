[bits 32]
global isr33
extern keyboard_handler

isr33:
    pusha
    push ds
    push es
    mov ax, 0x10                ; kernel data segments (we may have interrupted ring 3)
    mov ds, ax
    mov es, ax
    call keyboard_handler
    pop es
    pop ds
    popa
    iret
