#include "fmt.h"
#include "screen.h"

void print_hex(unsigned int v, int digits) {
    static const char hex[] = "0123456789ABCDEF";
    if (digits < 1) digits = 1;
    if (digits > 8) digits = 8;
    for (int i = digits - 1; i >= 0; i--) {
        putchar(hex[(v >> (i * 4)) & 0xF]);
    }
}

void print_dec(unsigned int v) {
    char buf[11];
    int n = 0;
    if (v == 0) {
        putchar('0');
        return;
    }
    while (v > 0) {
        buf[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (n > 0) {
        putchar(buf[--n]);
    }
}
