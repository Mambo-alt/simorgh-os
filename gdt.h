#ifndef GDT_H
#define GDT_H

/* Segment selectors. The low 2 bits are the privilege level (RPL). */
#define SEL_KERNEL_CODE 0x08
#define SEL_KERNEL_DATA 0x10
#define SEL_USER_CODE   0x1B    /* 0x18 | ring 3 */
#define SEL_USER_DATA   0x23    /* 0x20 | ring 3 */
#define SEL_TSS         0x28
#define SEL_USER_TLS    0x33    /* 0x30 | ring 3 */

void gdt_init(void);
void tss_set_kernel_stack(unsigned int top);          /* stack used on entry from ring 3 */
void gdt_set_tls(unsigned int lo, unsigned int hi);  /* descriptor behind selector 0x33 */
            /* kernel GDT + TSS (stack used on entry from ring 3) */

#endif
