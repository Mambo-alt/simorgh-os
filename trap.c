#include "trap.h"
#include "proc.h"
#include "rtc.h"
#include "timer.h"
#include "io.h"
#include "screen.h"
#include "fmt.h"

static const char *exception_name[32] = {
    "divide error", "debug", "NMI", "breakpoint", "overflow", "bound range",
    "invalid opcode", "device not available", "double fault", "coprocessor overrun",
    "invalid TSS", "segment not present", "stack fault", "general protection fault",
    "page fault", "reserved", "x87 FPU error", "alignment check", "machine check",
    "SIMD FPU error", "virtualization", "control protection", "reserved", "reserved",
    "reserved", "reserved", "reserved", "reserved", "hypervisor injection",
    "VMM communication", "security", "reserved"
};

static unsigned int read_cr2(void) {
    unsigned int v;
    __asm__ volatile ("mov %%cr2, %0" : "=r"(v));
    return v;
}

static void panic(regs_t *r, const char *why) {
    __asm__ volatile ("cli");
    print("\nKERNEL PANIC: ");
    print(why);
    print(" (int "); print_dec(r->int_no);
    print(", error 0x"); print_hex(r->err_code, 8);
    print(") at eip 0x"); print_hex(r->eip, 8);
    if (r->int_no == 14) { print(", address 0x"); print_hex(read_cr2(), 8); }
    print("\nSystem halted.\n");
    for (;;) {
        __asm__ volatile ("hlt");
    }
}

/* which signal a CPU exception means for a user program */
static int exception_signal(unsigned int vec) {
    switch (vec) {
        case 0:  return 8;     /* SIGFPE  */
        case 6:  return 4;     /* SIGILL  */
        case 3:  return 5;     /* SIGTRAP */
        default: return 11;    /* SIGSEGV */
    }
}

static void user_fault(regs_t *r, const char *what) {
    print("[kernel] ");
    print(current->name);
    print(" (pid "); print_dec((unsigned int)current->pid);
    print(") killed: "); print(what);
    print(" at eip 0x"); print_hex(r->eip, 8);
    print("\n");
    proc_exit_signal(exception_signal(r->int_no));         /* does not return */
}

static void page_fault(regs_t *r, int from_user) {
    unsigned int addr = read_cr2();

    if (from_user) {
        if (!(r->err_code & 1) && proc_grow_stack(addr, r->useresp)) return;   /* stack grew */
        print("[kernel] ");
        print(current->name);
        print(" (pid "); print_dec((unsigned int)current->pid);
        print(") killed: segmentation fault, address 0x"); print_hex(addr, 8);
        print(" at eip 0x"); print_hex(r->eip, 8);
        print("\n");
        proc_exit_signal(11);                               /* does not return */
    }
    panic(r, "page fault in the kernel");
}

void trap_handler(regs_t *r) {
    int from_user = (r->cs & 3) == 3;

    if (r->int_no == 0x80) {
        syscall_dispatch(r);
    } else if (r->int_no == 40) {                           /* real-time clock tick, 128 Hz */
        rtc_irq_ack();
        outb(0xA0, 0x20);
        outb(0x20, 0x20);
        timer_ticks();                                      /* keeps the PIT clock from wrapping unseen */
        proc_tick(from_user);
    } else if (r->int_no == 14) {
        page_fault(r, from_user);
    } else if (r->int_no < 32) {
        if (from_user) user_fault(r, exception_name[r->int_no]);
        panic(r, exception_name[r->int_no]);
    } else {                                                /* some other hardware interrupt: just acknowledge it */
        if (r->int_no >= 40) outb(0xA0, 0x20);
        outb(0x20, 0x20);
    }

    /* a user program that was told to die (Ctrl+C, kill) stops when it returns to user mode */
    if (from_user && current->killed) proc_exit_signal(current->killed);
}
