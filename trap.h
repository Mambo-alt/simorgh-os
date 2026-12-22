#ifndef TRAP_H
#define TRAP_H

/* Register frame built by isr_common (trap.asm), lowest address first. */
typedef struct regs {
    unsigned int gs, fs, es, ds;
    unsigned int edi, esi, ebp, esp_dummy, ebx, edx, ecx, eax;   /* pusha */
    unsigned int int_no, err_code;
    unsigned int eip, cs, eflags;        /* pushed by the CPU */
    unsigned int useresp, ss;            /* only when coming from ring 3 */
} regs_t;

void trap_handler(regs_t *r);            /* called by isr_common */
void syscall_dispatch(regs_t *r);        /* int 0x80 */

#endif
