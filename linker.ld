ENTRY(_start)

/* The kernel is loaded at physical 0x10000 but linked to run at 0xC0010000.
   kernel_entry.asm turns on paging before jumping to the C code. */

SECTIONS
{
    . = 0xC0010000;

    .text : AT(ADDR(.text) - 0xC0000000) {
        *(.text)
    }

    .rodata : AT(ADDR(.rodata) - 0xC0000000) {
        *(.rodata)
    }

    .data : AT(ADDR(.data) - 0xC0000000) {
        *(.data)
    }

    .bss (NOLOAD) : AT(ADDR(.bss) - 0xC0000000) {
        _bss_start = .;
        *(COMMON)
        *(.bss)
        _bss_end = .;
    }

    . = ALIGN(4096);
    _kernel_end = .;
}
