#include "gdt.h"

struct gdt_entry {
    unsigned short limit_low;
    unsigned short base_low;
    unsigned char  base_mid;
    unsigned char  access;
    unsigned char  gran;        /* high 4 bits: flags, low 4 bits: limit 19..16 */
    unsigned char  base_high;
} __attribute__((packed));

struct gdt_ptr {
    unsigned short limit;
    unsigned int   base;
} __attribute__((packed));

struct tss_entry {
    unsigned int   prev_tss;
    unsigned int   esp0;
    unsigned int   ss0;
    unsigned int   esp1, ss1, esp2, ss2;
    unsigned int   cr3, eip, eflags;
    unsigned int   eax, ecx, edx, ebx, esp, ebp, esi, edi;
    unsigned int   es, cs, ss, ds, fs, gs, ldt;
    unsigned short trap;
    unsigned short iomap_base;
} __attribute__((packed));

extern void gdt_flush(unsigned int gdt_ptr);
extern void tss_flush(void);

static struct gdt_entry gdt[7];
static struct gdt_ptr   gp;
static struct tss_entry tss;

/* stack the CPU switches to when an interrupt, exception or int 0x80 arrives from ring 3 */
static unsigned char kernel_trap_stack[8192] __attribute__((aligned(16)));

static void gdt_set(int i, unsigned int base, unsigned int limit,
                    unsigned char access, unsigned char flags) {
    gdt[i].limit_low = limit & 0xFFFF;
    gdt[i].base_low  = base & 0xFFFF;
    gdt[i].base_mid  = (base >> 16) & 0xFF;
    gdt[i].access    = access;
    gdt[i].gran      = ((limit >> 16) & 0x0F) | (flags & 0xF0);
    gdt[i].base_high = (base >> 24) & 0xFF;
}

void gdt_init(void) {
    gdt_set(0, 0, 0, 0, 0);                         /* null */
    gdt_set(1, 0, 0xFFFFF, 0x9A, 0xC0);             /* 0x08 kernel code, ring 0 */
    gdt_set(2, 0, 0xFFFFF, 0x92, 0xC0);             /* 0x10 kernel data, ring 0 */
    gdt_set(3, 0, 0xFFFFF, 0xFA, 0xC0);             /* 0x18 user code,   ring 3 */
    gdt_set(4, 0, 0xFFFFF, 0xF2, 0xC0);             /* 0x20 user data,   ring 3 */

    for (unsigned int i = 0; i < sizeof(tss); i++) ((unsigned char *)&tss)[i] = 0;
    tss.ss0  = SEL_KERNEL_DATA;
    tss.esp0 = (unsigned int)kernel_trap_stack + sizeof(kernel_trap_stack);
    tss.iomap_base = sizeof(tss);                   /* no I/O bitmap: ring 3 has no port access */
    gdt_set(5, (unsigned int)&tss, sizeof(tss) - 1, 0x89, 0x00);   /* 0x28 TSS */

    gdt_set(6, 0, 0, 0, 0);                         /* 0x30 per-process TLS slot (user selector 0x33) */

    gp.limit = sizeof(gdt) - 1;
    gp.base  = (unsigned int)&gdt;
    gdt_flush((unsigned int)&gp);
    tss_flush();
}

void tss_set_kernel_stack(unsigned int top) {
    tss.esp0 = top;
}

/* The TLS descriptor of the process that is about to run (set_thread_area). */
void gdt_set_tls(unsigned int lo, unsigned int hi) {
    unsigned int *e = (unsigned int *)&gdt[6];
    e[0] = lo;
    e[1] = hi;
}
