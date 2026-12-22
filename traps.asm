[bits 32]

extern trap_handler
extern isr33                    ; keyboard (isr_kb.asm)

section .text

; ---------- GDT / TSS loading ----------

global gdt_flush
gdt_flush:                      ; void gdt_flush(struct gdt_ptr *p)
    mov eax, [esp+4]
    lgdt [eax]
    mov ax, 0x10                ; kernel data selector
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    jmp 0x08:.reload_cs         ; far jump reloads CS with the kernel code selector
.reload_cs:
    ret

global tss_flush
tss_flush:                      ; void tss_flush(void)
    mov ax, 0x28                ; TSS selector
    ltr ax
    ret

; ---------- task switching ----------

; void switch_context(unsigned int *save_sp, unsigned int new_sp)
; Saves the callee-saved registers and flags of the running kernel context on
; its own stack, stores that stack pointer in *save_sp and continues on new_sp.
global switch_context
switch_context:
    mov eax, [esp+4]
    mov edx, [esp+8]
    pushfd
    push ebp
    push ebx
    push esi
    push edi
    mov [eax], esp
    mov esp, edx
    pop edi
    pop esi
    pop ebx
    pop ebp
    popfd
    ret

; ---------- exception, interrupt and system call entry ----------
; Every entry pushes: error code (real or 0), interrupt number, then jumps to
; isr_common, which builds a regs_t on the stack and calls trap_handler().

%macro ISR_NOERR 1
isr%1:
    push dword 0
    push dword %1
    jmp isr_common
%endmacro

%macro ISR_ERR 1
isr%1:
    push dword %1
    jmp isr_common
%endmacro

ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR   21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR   29
ISR_ERR   30
ISR_NOERR 31
ISR_NOERR 32
ISR_NOERR 34
ISR_NOERR 35
ISR_NOERR 36
ISR_NOERR 37
ISR_NOERR 38
ISR_NOERR 39
ISR_NOERR 40
ISR_NOERR 41
ISR_NOERR 42
ISR_NOERR 43
ISR_NOERR 44
ISR_NOERR 45
ISR_NOERR 46
ISR_NOERR 47

global isr128                   ; int 0x80 = system call
isr128:
    push dword 0
    push dword 0x80
    jmp isr_common

isr_common:
    pusha
    push ds
    push es
    push fs
    push gs
    mov ax, 0x10                ; kernel data segments (we may come from ring 3)
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    cld
    push esp                    ; argument: pointer to regs_t
    call trap_handler
    add esp, 4
global trap_return              ; a new process starts here, with esp at its regs_t
trap_return:
    pop gs
    pop fs
    pop es
    pop ds
    popa
    add esp, 8                  ; drop interrupt number and error code
    iretd

section .data
global isr_stub_table
isr_stub_table:
%assign i 0
%rep 48
%if i == 33
    dd isr33
%else
    dd isr %+ i
%endif
%assign i i+1
%endrep
