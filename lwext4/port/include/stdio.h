#ifndef PORT_STDIO_H
#define PORT_STDIO_H
#include <stddef.h>
#include <stdarg.h>
int printf(const char *fmt, ...);     /* only used by debug code, which is switched off */
#endif
