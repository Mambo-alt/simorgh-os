#include "screen.h"
#include "gdt.h"
#include "idt.h"
#include "keyboard.h"
#include "shell.h"
#include "timer.h"
#include "pci.h"
#include "rtl8139.h"
#include "net.h"
#include "heap.h"
#include "pmm.h"
#include "vmm.h"
#include "vfs.h"
#include "users.h"
#include "proc.h"
#include "rtc.h"
#include "initrd.h"

void kernel_main(void) {
    clear_screen();
    print("Simorgh 0.6.1\n\n");

    gdt_init();
    keyboard_init();
    idt_init();

    vmm_init();
    pmm_init();

    if (heap_init() == 0) {
        print("[ OK ] Heap     16 MB\n");
        proc_init();
        if (vfs_init() == 0) {
            print("[ OK ] VFS      tmpfs on /\n");
        }
    }

    timer_init();
    rtc_init();
    pci_scan();
    if (rtl8139_init() == 0) {
        print("[ OK ] Network  RTL8139\n");
        net_init();
    } else {
        print("[WARN] Network  no card found\n");
    }

    users_init();
    initrd_init();
    shell_init();


    while (1) {
        key_event_t ev;
        int any = 0;

        proc_reap_orphans();

        while (keyboard_poll(&ev)) {
            shell_handle_event(&ev);
            any = 1;
        }

        if (!any) {
            asm volatile ("hlt");
        }
    }
}
