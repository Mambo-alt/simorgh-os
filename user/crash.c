#include "ulib.h"

/* Does something a program must not be allowed to do. The kernel has to stop
   it without harming anything else.
     crash          write to address 0
     crash kernel   read kernel memory
     crash priv     run a privileged instruction
     crash div      divide by zero */
int main(int argc, char **argv) {
    char mode = argc > 1 ? argv[1][0] : 'n';
    puts("crash: about to misbehave...\n");
    if (mode == 'k') {
        volatile int v = *(volatile int *)0xC0100000u;
        (void)v;
    } else if (mode == 'p') {
        __asm__ volatile ("cli");
    } else if (mode == 'd') {
        __asm__ volatile ("xorl %%edx, %%edx\n\txorl %%ecx, %%ecx\n\tdivl %%ecx" : : : "eax", "ecx", "edx");
    } else {
        *(volatile int *)0 = 1;
    }
    puts("crash: this must not be printed\n");
    return 0;
}
