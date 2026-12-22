#include "ulib.h"

/* reads one line from the keyboard and shows it in upper case */
int main(void) {
    char buf[128];
    puts("type a line: ");
    int n = read(0, buf, 127);
    if (n < 0) return 1;
    for (int i = 0; i < n; i++) if (buf[i] >= 'a' && buf[i] <= 'z') buf[i] = (char)(buf[i] - 32);
    puts("you typed (");
    putnum(n);
    puts(" bytes): ");
    write(1, buf, (uint)n);
    return 0;
}
