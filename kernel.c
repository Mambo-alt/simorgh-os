#include "screen.h"
#include "idt.h"
#include "keyboard.h"
#include "shell.h"
#include "timer.h"
#include "pci.h"
#include "rtl8139.h"
#include "net.h"

void kernel_main(void) {
    clear_screen();
    print("Welcome to the Simorgh 0.5.5!\n");

    keyboard_init();
    idt_init();

    timer_init();
    pci_scan();
    if (rtl8139_init() == 0) {
        print("Network: RTL8139 ready\n");
        net_init();
    } else {
        print("Network: no card found\n");
    }

    shell_init();


    while (1) {
        key_event_t ev;
        int any = 0;

        while (keyboard_poll(&ev)) {
            shell_handle_event(&ev);
            any = 1;
        }

        if (!any) {
            asm volatile ("hlt");
        }
    }
}
