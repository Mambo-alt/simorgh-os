#include "ulib.h"

int main(int argc, char **argv) {
    puts("Hello from user space! pid=");
    putnum(getpid());
    puts(" uid=");
    putnum(getuid());
    if (argc > 1) {
        puts(" args:");
        for (int i = 1; i < argc; i++) { puts(" "); puts(argv[i]); }
    }
    puts("\n");
    return 0;
}
