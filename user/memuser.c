#include "ulib.h"

static int deep(int depth) {
    volatile char pad[1024];               /* 1 KB per level: forces the stack to grow */
    for (int i = 0; i < 1024; i += 256) pad[i] = (char)depth;
    if (depth == 0) return pad[0];
    return deep(depth - 1) + pad[256] % 3;
}

int main(void) {
    /* brk: grow by 1 MB, fill it, shrink back */
    uint old = (uint)brk(0);
    uint top = (uint)brk(old + 1024 * 1024);
    if (top != old + 1024 * 1024) return fail("memuser", "brk did not grow");
    for (uint a = old; a < top; a += 4096) *(volatile char *)a = (char)(a >> 12);
    for (uint a = old; a < top; a += 4096)
        if (*(volatile char *)a != (char)(a >> 12)) return fail("memuser", "brk memory lost data");
    if ((uint)brk(old) != old) return fail("memuser", "brk did not shrink");

    /* mmap: 4 MB of anonymous memory */
    char *m = (char *)mmap_anon(4 * 1024 * 1024);
    if ((uint)m >= 0xFFFFF000u || m == 0) return fail("memuser", "mmap failed");
    for (uint i = 0; i < 4 * 1024 * 1024; i += 4096) m[i] = (char)(i >> 12);
    for (uint i = 0; i < 4 * 1024 * 1024; i += 4096)
        if (m[i] != (char)(i >> 12)) return fail("memuser", "mmap memory lost data");
    if (munmap(m, 4 * 1024 * 1024) != 0) return fail("memuser", "munmap failed");

    /* a few hundred KB of stack: far more than the 64 KB mapped at start */
    deep(300);

    puts("memuser: ok\n");
    return 0;
}
