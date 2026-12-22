#ifndef CONSOLE_H
#define CONSOLE_H

#include "keyboard.h"

/* The console: keyboard in, screen out, with a simple line discipline
   (echo, backspace, a line is delivered when Enter is pressed). */

void console_input(const key_event_t *ev);          /* key from the keyboard */
int  console_read(void *buf, unsigned int n);       /* blocks until a line is ready */
int  console_write(const void *buf, unsigned int n);
void console_set_foreground(int pid);               /* Ctrl+C is sent to this process */

#endif
