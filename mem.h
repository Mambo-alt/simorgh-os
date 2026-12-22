#ifndef MEM_H
#define MEM_H

/*
 * Memory layout.
 *
 *   0x00000000 - 0xBFFFFFFF   user space (3 GB), one page directory per process
 *   0xC0000000 - 0xF7FFFFFF   kernel: all physical RAM (up to 896 MB) is mapped here,
 *                             so physical address P is at virtual P + KERNEL_VBASE
 *
 * The kernel itself is loaded at physical 0x10000 and runs at 0xC0010000.
 */

#define KERNEL_VBASE        0xC0000000u
#define KERNEL_DIRECT_MAX   0x38000000u        /* 896 MiB of RAM can be used */
#define PAGE_SIZE           4096u
#define USER_TOP            0xC0000000u        /* first address that is not user space */

#define P2V(p)  ((void *)((unsigned int)(p) + KERNEL_VBASE))
#define V2P(v)  ((unsigned int)(v) - KERNEL_VBASE)

#define VGA_TEXT_BUFFER     ((char *)(KERNEL_VBASE + 0xB8000))

/* memory map written by the bootloader (BIOS E820): count at 0x600, entries from 0x604 */
#define E820_COUNT_ADDR     0x600u
#define E820_ENTRIES_ADDR   0x604u
#define E820_MAX            32

#endif
