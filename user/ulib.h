#ifndef ULIB_H
#define ULIB_H

/* Minimal support for the small test programs: Linux 32-bit system calls and a few helpers. */

#pragma GCC diagnostic ignored "-Wunused-function"

typedef unsigned int uint;

static inline int sys0(int n) {
    int r; __asm__ volatile ("int $0x80" : "=a"(r) : "a"(n) : "memory"); return r;
}
static inline int sys1(int n, int a) {
    int r; __asm__ volatile ("int $0x80" : "=a"(r) : "a"(n), "b"(a) : "memory"); return r;
}
static inline int sys2(int n, int a, int b) {
    int r; __asm__ volatile ("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b) : "memory"); return r;
}
static inline int sys3(int n, int a, int b, int c) {
    int r; __asm__ volatile ("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory"); return r;
}
static inline int sys6(int n, int a, int b, int c, int d, int e, int f) {
    int r;
    __asm__ volatile ("push %%ebp; mov %7, %%ebp; int $0x80; pop %%ebp"
                      : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c), "S"(d), "D"(e), "m"(f) : "memory");
    return r;
}

#define O_RDONLY    0
#define O_WRONLY    1
#define O_RDWR      2
#define O_CREAT     0100
#define O_DIRECTORY 0200000

static inline void exit(int code)                  { sys1(1, code); for (;;) { } }
static inline int  fork(void)                      { return sys0(2); }
static inline int  read(int fd, void *b, uint n)   { return sys3(3, fd, (int)b, (int)n); }
static inline int  write(int fd, const void *b, uint n) { return sys3(4, fd, (int)b, (int)n); }
static inline int  open(const char *p, int fl)     { return sys3(5, (int)p, fl, 0); }
static inline int  close(int fd)                   { return sys1(6, fd); }
static inline int  waitpid(int pid, int *st, int o){ return sys3(7, pid, (int)st, o); }
static inline int  execve(const char *p, char **a, char **e) { return sys3(11, (int)p, (int)a, (int)e); }
static inline int  getpid(void)                    { return sys0(20); }
static inline int  getuid(void)                    { return sys0(24); }
static inline int  kill(int pid, int sig)          { return sys2(37, pid, sig); }
static inline int  dup2(int a, int b)              { return sys2(63, a, b); }
static inline int  pipe(int fds[2])                { return sys1(42, (int)fds); }
static inline int  brk(uint addr)                  { return sys1(45, (int)addr); }
static inline int  nanosleep_ms(uint ms) {
    uint ts[2] = { ms / 1000, (ms % 1000) * 1000000u };
    return sys2(162, (int)ts, 0);
}
static inline int  getdents64(int fd, void *b, uint n) { return sys3(220, fd, (int)b, (int)n); }
static inline void *mmap_anon(uint len) {
    return (void *)sys6(192, 0, (int)len, 3, 0x22, -1, 0);   /* PROT_READ|WRITE, MAP_PRIVATE|MAP_ANONYMOUS */
}
static inline int  munmap(void *a, uint len)       { return sys2(91, (int)a, (int)len); }
static inline uint now_ms(void) {
    uint tv[2];
    sys2(78, (int)tv, 0);
    return tv[0] * 1000u + tv[1] / 1000u;
}

static uint strlen(const char *s) { uint n = 0; while (s[n]) n++; return n; }

static void puts(const char *s) { write(1, s, strlen(s)); }

static void putnum(int v) {
    char b[16]; int i = 15; b[i] = 0;
    int neg = v < 0; uint u = neg ? (uint)(-v) : (uint)v;
    do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u);
    if (neg) b[--i] = '-';
    puts(b + i);
}

static int fail(const char *prog, const char *msg) {
    puts(prog); puts(": FAILED - "); puts(msg); puts("\n");
    return 1;
}

int main();                     /* each program defines main(void) or main(argc, argv) */

void _cmain(uint *sp);
__asm__(".text\n"
        ".globl _start\n"
        "_start:\n"
        "    xorl %ebp, %ebp\n"
        "    movl %esp, %eax\n"
        "    andl $-16, %esp\n"
        "    pushl %eax\n"
        "    call _cmain\n"
        "    hlt\n");

void _cmain(uint *sp) {
    exit(main((int)sp[0], (char **)(sp + 1)));
}

#endif
