#include "ulib.h"

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : ".";
    int fd = open(path, O_RDONLY | O_DIRECTORY);
    if (fd < 0) { puts("ls: cannot open "); puts(path); puts("\n"); return 1; }

    char buf[512];
    int n;
    while ((n = getdents64(fd, buf, sizeof(buf))) > 0) {
        for (int off = 0; off < n; ) {
            unsigned short reclen = *(unsigned short *)(buf + off + 16);
            unsigned char type = (unsigned char)buf[off + 18];
            const char *name = buf + off + 19;
            if (!(name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0)))) {
                puts(name);
                if (type == 4) puts("/");
                puts("\n");
            }
            off += reclen;
        }
    }
    close(fd);
    return 0;
}
