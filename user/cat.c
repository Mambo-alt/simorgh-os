#include "ulib.h"

int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) { puts("cat: cannot open "); puts(argv[i]); puts("\n"); return 1; }
        char buf[256];
        int n;
        while ((n = read(fd, buf, sizeof(buf))) > 0) write(1, buf, (uint)n);
        close(fd);
    }
    return 0;
}
