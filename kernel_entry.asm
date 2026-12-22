[bits 32]

KERNEL_VBASE equ 0xC0000000

[extern kernel_main]
[extern _bss_start]
[extern _bss_end]

global _start
global boot_pd
global boot_stack_top

section .text
_start:
    ; The bootloader jumps here at physical address 0x10000 with paging off.
    cli

    ; ---- turn on paging with the boot page directory ----
    mov eax, cr4
    or eax, 0x10                    ; PSE: allow 4 MiB pages
    mov cr4, eax
    mov eax, boot_pd - KERNEL_VBASE ; physical address of the directory
    mov cr3, eax
    mov eax, cr0
    or eax, 0x80000000              ; PG
    mov cr0, eax

    mov eax, .higher                ; jump to the real (virtual) address
    jmp eax

.higher:
    ; ---- zero .bss ----
    mov edi, _bss_start
    mov ecx, _bss_end
    sub ecx, edi
    jz .bss_done
    xor eax, eax
    cld
    rep stosb
.bss_done:

    mov esp, boot_stack_top
    xor ebp, ebp
    call kernel_main

.hang:
    cli
    hlt
    jmp .hang

; ---- boot page directory ----
; entries 0-3     : identity map of the first 16 MiB (only needed for the jump above,
;                   the kernel removes it early in vmm_init)
; entries 768-991 : physical 0 .. 896 MiB mapped at 0xC0000000 (supervisor, 4 MiB pages)
section .data
align 4096
boot_pd:
%assign i 0
%rep 1024
%if i < 4
    dd (i * 0x400000) | 0x83
%elif i >= 768 && i < 768 + 224
    dd ((i - 768) * 0x400000) | 0x83
%else
    dd 0
%endif
%assign i i+1
%endrep

section .bss
align 16
boot_stack: resb 32768
boot_stack_top:
