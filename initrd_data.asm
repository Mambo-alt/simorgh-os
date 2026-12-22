[bits 32]

; The test programs are built as ELF files (user/*.elf) and linked into the
; kernel image. initrd.c copies them into /bin at boot.

section .rodata

%macro INITRD 2
global initrd_%1_start
global initrd_%1_end
initrd_%1_start:
    incbin %2
initrd_%1_end:
%endmacro

INITRD hello, "user/hello.elf"
INITRD forktest, "user/forktest.elf"
INITRD exectest, "user/exectest.elf"
INITRD pipetest, "user/pipetest.elf"
INITRD memuser, "user/memuser.elf"
INITRD spin, "user/spin.elf"
INITRD crash, "user/crash.elf"
INITRD catline, "user/catline.elf"
INITRD ls, "user/ls.elf"
INITRD cat, "user/cat.elf"
