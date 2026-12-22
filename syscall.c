#include "trap.h"
#include "proc.h"
#include "vfs.h"
#include "vmm.h"
#include "pmm.h"
#include "heap.h"
#include "gdt.h"
#include "rtc.h"
#include "timer.h"
#include "screen.h"
#include "fmt.h"
#include "kerrno.h"
#include "kstring.h"

/*
 * System calls use the 32-bit Linux interface: int 0x80, number in eax,
 * arguments in ebx, ecx, edx, esi, edi, ebp, result (or -errno) in eax.
 */

#define SYS_exit          1
#define SYS_fork          2
#define SYS_read          3
#define SYS_write         4
#define SYS_open          5
#define SYS_close         6
#define SYS_waitpid       7
#define SYS_unlink       10
#define SYS_execve       11
#define SYS_chdir        12
#define SYS_time         13
#define SYS_lseek        19
#define SYS_getpid       20
#define SYS_getuid       24
#define SYS_access       33
#define SYS_chmod        15
#define SYS_lchown       16
#define SYS_chown       182
#define SYS_lchown32    198
#define SYS_chown32     212
#define SYS_kill         37
#define SYS_mkdir        39
#define SYS_rmdir        40
#define SYS_dup          41
#define SYS_pipe         42
#define SYS_brk          45
#define SYS_getgid       47
#define SYS_geteuid      49
#define SYS_getegid      50
#define SYS_ioctl        54
#define SYS_umask        60
#define SYS_dup2         63
#define SYS_getppid      64
#define SYS_gettimeofday 78
#define SYS_munmap       91
#define SYS_wait4       114
#define SYS_clone       120
#define SYS_uname       122
#define SYS_mprotect    125
#define SYS__llseek     140
#define SYS_readv       145
#define SYS_writev      146
#define SYS_sched_yield 158
#define SYS_nanosleep   162
#define SYS_rt_sigaction   174
#define SYS_rt_sigprocmask 175
#define SYS_getcwd      183
#define SYS_vfork       190
#define SYS_ugetrlimit  191
#define SYS_mmap2       192
#define SYS_stat64      195
#define SYS_lstat64     196
#define SYS_fstat64     197
#define SYS_getuid32    199
#define SYS_getgid32    200
#define SYS_geteuid32   201
#define SYS_getegid32   202
#define SYS_getdents64  220
#define SYS_fcntl64     221
#define SYS_gettid      224
#define SYS_futex       240
#define SYS_set_thread_area 243
#define SYS_exit_group  252
#define SYS_set_tid_address 258
#define SYS_clock_gettime 265
#define SYS_clock_gettime64 403
#define SYS_dup3        330
#define SYS_pipe2       331

#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20
#define PROT_WRITE    2

/* ---------- access to user memory (the process's page directory is the active one) ---------- */

static int uok(unsigned int va, unsigned int n, int write) {
    return vmm_check_user(current->pgdir, va, n, write);
}

static int copy_out(unsigned int va, const void *src, unsigned int n) {
    if (!uok(va, n, 1)) return -EFAULT;
    memcpy((void *)va, src, n);
    return 0;
}

static int copy_in(void *dst, unsigned int va, unsigned int n) {
    if (!uok(va, n, 0)) return -EFAULT;
    memcpy(dst, (const void *)va, n);
    return 0;
}

/* copies a NUL-terminated string, returns its length or -errno */
static int get_user_str(char *dst, unsigned int va, unsigned int max) {
    for (unsigned int i = 0; i < max; i++) {
        if (i == 0 || ((va + i) & (PAGE_SIZE - 1)) == 0) {
            if (!uok(va + i, 1, 0)) return -EFAULT;
        }
        dst[i] = *(const char *)(va + i);
        if (dst[i] == '\0') return (int)i;
    }
    return -ENAMETOOLONG;
}

/* ---------- paths ---------- */

static int normalize(const char *in, char *out) {
    int o = 0;
    const char *p = in;
    out[o++] = '/';
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        int len = (int)(p - s);
        if (len == 1 && s[0] == '.') continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            while (o > 1 && out[o - 1] != '/') o--;
            if (o > 1) o--;
            continue;
        }
        if (o + len + 2 >= VFS_PATH_MAX) return -ENAMETOOLONG;
        if (o > 1) out[o++] = '/';
        memcpy(out + o, s, (size_t)len);
        o += len;
    }
    out[o] = '\0';
    return 0;
}

/* user path (absolute or relative to the current directory) -> clean absolute path */
static int user_path(unsigned int upath, char *out) {
    char raw[VFS_PATH_MAX];
    char joined[VFS_PATH_MAX * 2];
    int n = get_user_str(raw, upath, sizeof(raw));
    if (n < 0) return n;
    if (n == 0) return -ENOENT;
    if (raw[0] == '/') {
        return normalize(raw, out);
    }
    size_t cl = strlen(current->cwd);
    if (cl + 1 + (size_t)n >= sizeof(joined)) return -ENAMETOOLONG;
    memcpy(joined, current->cwd, cl);
    joined[cl] = '/';
    memcpy(joined + cl + 1, raw, (size_t)n + 1);
    return normalize(joined, out);
}

/* ---------- time ---------- */

static unsigned int now_epoch(void) { return rtc_boot_epoch() + timer_ms() / 1000; }

/* ---------- files ---------- */

static int sys_open(unsigned int upath, int flags, unsigned int mode) {
    char path[VFS_PATH_MAX];
    int rc = user_path(upath, path);
    if (rc < 0) return rc;
    return vfs_open_mode(path, flags, mode);
}

static int sys_read(int fd, unsigned int ubuf, unsigned int n) {
    if (!uok(ubuf, n, 1)) return -EFAULT;
    return vfs_read(fd, (void *)ubuf, n);
}

static int sys_write(int fd, unsigned int ubuf, unsigned int n) {
    if (!uok(ubuf, n, 0)) return -EFAULT;
    return vfs_write(fd, (const void *)ubuf, n);
}

static int sys_rwv(int fd, unsigned int uiov, unsigned int cnt, int is_write) {
    if (cnt > 16) return -EINVAL;
    int total = 0;
    for (unsigned int i = 0; i < cnt; i++) {
        unsigned int iov[2];
        int rc = copy_in(iov, uiov + i * 8, 8);
        if (rc < 0) return total ? total : rc;
        if (iov[1] == 0) continue;
        rc = is_write ? sys_write(fd, iov[0], iov[1]) : sys_read(fd, iov[0], iov[1]);
        if (rc < 0) return total ? total : rc;
        total += rc;
        if ((unsigned int)rc < iov[1]) break;
    }
    return total;
}

static void fill_stat64(unsigned char *b, const vfs_stat_t *st) {
    unsigned int mode, blocks = (st->size + 511) / 512;
    unsigned int t = rtc_boot_epoch();
    switch (st->type) {
        case VFS_DIR:  mode = 0040000; break;     /* S_IFDIR */
        case VFS_CHR:  mode = 0020000; break;     /* S_IFCHR */
        case VFS_PIPE: mode = 0010000; break;     /* S_IFIFO */
        default:       mode = 0100000; break;     /* S_IFREG */
    }
    mode |= st->mode & 07777;
    memset(b, 0, 96);
    *(unsigned int *)(b + 12) = st->ino;
    *(unsigned int *)(b + 16) = mode;
    *(unsigned int *)(b + 20) = 1;
    *(unsigned int *)(b + 24) = st->uid;
    *(unsigned int *)(b + 28) = st->gid;
    *(unsigned int *)(b + 44) = st->size;
    *(unsigned int *)(b + 52) = PAGE_SIZE;
    *(unsigned int *)(b + 56) = blocks;
    *(unsigned int *)(b + 64) = t;
    *(unsigned int *)(b + 72) = t;
    *(unsigned int *)(b + 80) = t;
    *(unsigned int *)(b + 88) = st->ino;
}

static int sys_stat(unsigned int upath, unsigned int ubuf) {
    char path[VFS_PATH_MAX];
    vfs_stat_t st;
    unsigned char b[96];
    int rc = user_path(upath, path);
    if (rc < 0) return rc;
    rc = vfs_stat(path, &st);
    if (rc < 0) return rc;
    fill_stat64(b, &st);
    return copy_out(ubuf, b, 96);
}

static int sys_fstat(int fd, unsigned int ubuf) {
    vfs_stat_t st;
    unsigned char b[96];
    int rc = vfs_fstat(fd, &st);
    if (rc < 0) return rc;
    fill_stat64(b, &st);
    return copy_out(ubuf, b, 96);
}

static int sys_getdents64(int fd, unsigned int ubuf, unsigned int count) {
    file_t *f = vfs_get_file(fd);
    if (!f) return -EBADF;
    if (f->v->type != VFS_DIR) return -ENOTDIR;
    if (!uok(ubuf, count, 1)) return -EFAULT;

    unsigned int used = 0;
    for (;;) {
        vfs_dirent_t de;
        if (vfs_readdir(fd, f->off, &de) != 0) break;
        unsigned int nl = (unsigned int)strlen(de.name);
        unsigned int reclen = (19 + nl + 1 + 7) & ~7u;
        if (used + reclen > count) {
            if (used == 0) return -EINVAL;
            break;
        }
        unsigned char *rec = (unsigned char *)(ubuf + used);
        memset(rec, 0, reclen);
        *(unsigned int *)(rec + 0) = de.ino;
        *(unsigned int *)(rec + 8) = f->off + 1;
        *(unsigned short *)(rec + 16) = (unsigned short)reclen;
        rec[18] = (de.type == VFS_DIR) ? 4 : (de.type == VFS_CHR) ? 2 : (de.type == VFS_PIPE) ? 1 : 8;
        memcpy(rec + 19, de.name, nl + 1);
        used += reclen;
        f->off++;
    }
    return (int)used;
}

static int sys_pipe(unsigned int ufds) {
    int fds[2];
    if (!uok(ufds, 8, 1)) return -EFAULT;
    int rc = vfs_pipe(fds);
    if (rc < 0) return rc;
    memcpy((void *)ufds, fds, 8);
    return 0;
}

static int sys_fcntl(int fd, int cmd, unsigned int arg) {
    file_t *f = vfs_get_file(fd);
    if (!f) return -EBADF;
    switch (cmd) {
        case 0: {                                       /* F_DUPFD */
            int nfd = -1;
            for (int i = (int)arg; i < VFS_MAX_FD; i++) {
                if (!proc_fdtable()->f[i]) { nfd = i; break; }
            }
            if (nfd < 0) return -EMFILE;
            proc_fdtable()->f[nfd] = f;
            f->refs++;
            return nfd;
        }
        case 1: case 2: return 0;                       /* F_GETFD, F_SETFD */
        case 3: return f->flags;                        /* F_GETFL */
        case 4: return 0;                               /* F_SETFL */
        default: return -EINVAL;
    }
}

static int sys_chdir(unsigned int upath) {
    char path[VFS_PATH_MAX];
    vfs_stat_t st;
    int rc = user_path(upath, path);
    if (rc < 0) return rc;
    rc = vfs_stat(path, &st);
    if (rc < 0) return rc;
    if (st.type != VFS_DIR) return -ENOTDIR;
    memcpy(current->cwd, path, strlen(path) + 1);
    return 0;
}

static int sys_getcwd(unsigned int ubuf, unsigned int size) {
    unsigned int n = (unsigned int)strlen(current->cwd) + 1;
    if (n > size) return -ERANGE;
    int rc = copy_out(ubuf, current->cwd, n);
    return rc < 0 ? rc : (int)n;
}

static int sys_path_op(unsigned int upath, int op, unsigned int arg) {
    char path[VFS_PATH_MAX];
    int rc = user_path(upath, path);
    if (rc < 0) return rc;
    switch (op) {
        case 0: return vfs_mkdir_mode(path, arg);
        case 1: return vfs_rmdir(path);
        case 2: return vfs_unlink(path);
        case 4: return vfs_chmod(path, arg);
        default: return vfs_access(path, (int)(arg & 7));   /* access */
    }
}

static int sys_chown(unsigned int upath, unsigned int uid, unsigned int gid) {
    char path[VFS_PATH_MAX];
    int rc = user_path(upath, path);
    if (rc < 0) return rc;
    return vfs_chown(path, (int)uid, (int)gid);          /* 0xFFFFFFFF = -1 = keep */
}

static int sys_llseek(int fd, unsigned int hi, unsigned int lo, unsigned int uresult, int whence) {
    if ((int)lo < 0 ? hi != 0xFFFFFFFFu : hi != 0) return -EINVAL;      /* 32-bit offsets only */
    int pos = vfs_lseek(fd, (int)lo, whence);
    if (pos < 0) return pos;
    unsigned int out[2] = { (unsigned int)pos, 0 };
    return copy_out(uresult, out, 8);
}

/* ---------- memory ---------- */

static void unmap_range(unsigned int base, unsigned int size) {
    for (unsigned int a = base; a < base + size; a += PAGE_SIZE) vmm_unmap(current->pgdir, a, 1);
}

static int sys_mmap2(unsigned int addr, unsigned int len, unsigned int flags, int fd, unsigned int pgoff) {
    if (len == 0) return -EINVAL;
    unsigned int size = (len + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    if (size < len) return -ENOMEM;

    unsigned int base;
    int fixed = (flags & MAP_FIXED) != 0;
    if (fixed) {
        if ((addr & (PAGE_SIZE - 1)) || addr < PAGE_SIZE || addr >= USER_TOP || size > USER_TOP - addr)
            return -EINVAL;
        base = addr;
        unmap_range(base, size);
    } else {
        if (current->mmap_next < MMAP_BOTTOM + size) return -ENOMEM;
        base = current->mmap_next - size;
    }

    for (unsigned int a = base; a < base + size; a += PAGE_SIZE) {
        if (vmm_map_new(current->pgdir, a, PTE_W | PTE_U) < 0) {
            unmap_range(base, a - base);
            return -ENOMEM;
        }
    }

    if (!(flags & MAP_ANONYMOUS)) {                    /* private copy of a file */
        file_t *f = vfs_get_file(fd);
        if (!f || !f->v->ops->read) { unmap_range(base, size); return -EBADF; }
        for (unsigned int off = 0; off < size; off += PAGE_SIZE) {
            unsigned int pte = vmm_pte(current->pgdir, base + off);
            f->v->ops->read(f->v, pgoff * PAGE_SIZE + off, P2V(pte & ~0xFFFu), PAGE_SIZE);
        }
    }

    if (!fixed) current->mmap_next = base;
    return (int)base;
}

static int sys_munmap(unsigned int addr, unsigned int len) {
    if ((addr & (PAGE_SIZE - 1)) || len == 0 || addr >= USER_TOP || len > USER_TOP - addr) return -EINVAL;
    unmap_range(addr, (len + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1));
    return 0;
}

static int sys_mprotect(unsigned int addr, unsigned int len, unsigned int prot) {
    if ((addr & (PAGE_SIZE - 1)) || addr >= USER_TOP || len > USER_TOP - addr) return -EINVAL;
    for (unsigned int a = addr; a < addr + len; a += PAGE_SIZE) {
        unsigned int pte = vmm_pte(current->pgdir, a);
        if (!pte) return -ENOMEM;
        unsigned int fl = (pte & 0xFFFu) & ~PTE_W;
        if (prot & PROT_WRITE) fl |= PTE_W;
        vmm_map(current->pgdir, a, pte & ~0xFFFu, fl);
    }
    return 0;
}

static unsigned int sys_brk(unsigned int addr) {
    proc_t *p = current;
    if (addr < p->brk_start) return p->brk;
    if (addr > p->brk_start + 0x10000000u) return p->brk;

    unsigned int old_top = (p->brk + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    unsigned int new_top = (addr + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    if (new_top > old_top) {
        for (unsigned int a = old_top; a < new_top; a += PAGE_SIZE) {
            if (vmm_map_new(p->pgdir, a, PTE_W | PTE_U) < 0) {
                unmap_range(old_top, a - old_top);
                return p->brk;
            }
        }
    } else {
        for (unsigned int a = new_top; a < old_top; a += PAGE_SIZE) vmm_unmap(p->pgdir, a, 1);
    }
    p->brk = addr;
    return addr;
}

static int sys_set_thread_area(unsigned int uinfo) {
    unsigned int d[4];
    int rc = copy_in(d, uinfo, 16);
    if (rc < 0) return rc;
    if (d[0] == 0xFFFFFFFFu) {
        d[0] = 6;
        rc = copy_out(uinfo, d, 4);
        if (rc < 0) return rc;
    } else if (d[0] != 6) {
        return -EINVAL;
    }
    unsigned int base = d[1], limit = d[2], fl = d[3];
    unsigned int access = 0xF2;                          /* present, ring 3, data, writable */
    if (fl & 0x08) access &= ~2u;                        /* read-only */
    if (fl & 0x20) access &= ~0x80u;                     /* not present */
    unsigned int lo = (limit & 0xFFFF) | (base << 16);
    unsigned int hi = (base & 0xFF000000u) | ((base >> 16) & 0xFF) | (access << 8) |
                      (limit & 0xF0000u) |
                      ((fl & 0x10) ? (1u << 23) : 0) | ((fl & 0x01) ? (1u << 22) : 0) |
                      ((fl & 0x40) ? (1u << 20) : 0);
    current->tls_lo = lo;
    current->tls_hi = hi;
    gdt_set_tls(lo, hi);
    return 0;
}

/* ---------- processes ---------- */

#define STRV_MAX 64
typedef struct {
    char        *ptr[STRV_MAX + 1];
    char         data[16384];
    unsigned int used;
    int          n;
} strv_t;

static int strv_copy(strv_t *sv, unsigned int uvec) {
    sv->n = 0;
    sv->used = 0;
    sv->ptr[0] = 0;
    if (!uvec) return 0;
    for (;;) {
        if (sv->n >= STRV_MAX) return -E2BIG;
        unsigned int sp;
        int rc = copy_in(&sp, uvec + 4u * (unsigned int)sv->n, 4);
        if (rc < 0) return rc;
        if (!sp) break;
        int len = get_user_str(sv->data + sv->used, sp, sizeof(sv->data) - sv->used);
        if (len < 0) return len == -ENAMETOOLONG ? -E2BIG : len;
        sv->ptr[sv->n++] = sv->data + sv->used;
        sv->used += (unsigned int)len + 1;
    }
    sv->ptr[sv->n] = 0;
    return 0;
}

static int sys_execve(regs_t *r, unsigned int upath, unsigned int uargv, unsigned int uenvp) {
    char path[VFS_PATH_MAX];
    int rc = user_path(upath, path);
    if (rc < 0) return rc;

    strv_t *sv = (strv_t *)kmalloc(sizeof(strv_t) * 2);
    if (!sv) return -ENOMEM;
    rc = strv_copy(&sv[0], uargv);
    if (rc == 0) rc = strv_copy(&sv[1], uenvp);
    if (rc == 0) rc = proc_exec(r, path, sv[0].ptr, sv[1].ptr);
    kfree(sv);
    return rc;
}

static int sys_wait4(int pid, unsigned int ustatus, int options) {
    int st = 0;
    int rc = proc_waitpid(pid, &st, options);
    if (rc > 0 && ustatus) {
        int c = copy_out(ustatus, &st, 4);
        if (c < 0) return c;
    }
    return rc;
}

static int sys_nanosleep(unsigned int ureq, unsigned int urem) {
    unsigned int ts[2];
    int rc = copy_in(ts, ureq, 8);
    if (rc < 0) return rc;
    unsigned int ms = ts[0] * 1000u + ts[1] / 1000000u;
    if (ms == 0 && (ts[0] || ts[1])) ms = 1;
    proc_sleep_ms(ms);
    if (proc_interrupted()) return -EINTR;
    if (urem) {
        unsigned int z[2] = { 0, 0 };
        copy_out(urem, z, 8);
    }
    return 0;
}

/* wide = 1: the 64-bit timespec of the newer system call (16 bytes) */
static int sys_clock_gettime(int clk, unsigned int uts, int wide) {
    unsigned int ms = timer_ms();
    unsigned int sec = (clk == 0) ? rtc_boot_epoch() + ms / 1000 : ms / 1000;
    unsigned int nsec = (ms % 1000) * 1000000u;
    if (wide) {
        unsigned int ts[4] = { sec, 0, nsec, 0 };
        return copy_out(uts, ts, 16);
    }
    unsigned int ts[2] = { sec, nsec };
    return copy_out(uts, ts, 8);
}

/* ioctl: enough of the terminal interface for isatty() and line buffering */
static int sys_ioctl(int fd, unsigned int req, unsigned int arg) {
    file_t *f = vfs_get_file(fd);
    if (!f) return -EBADF;
    if (!devfs_isatty(f->v)) return -ENOTTY;
    switch (req) {
        case 0x5413: {                                   /* TIOCGWINSZ */
            unsigned short ws[4] = { 25, 80, 0, 0 };
            return copy_out(arg, ws, 8);
        }
        case 0x5401: {                                   /* TCGETS */
            unsigned int t[9];
            memset(t, 0, sizeof(t));
            t[0] = 0x0500;                               /* ICRNL | IXON */
            t[1] = 0x0005;                               /* OPOST | ONLCR */
            t[2] = 0x00BF;                               /* CS8 | CREAD | B38400 */
            t[3] = 0x8A3B;                               /* ISIG | ICANON | ECHO | ... */
            return copy_out(arg, t, 36);
        }
        case 0x5402: case 0x5403: case 0x5404:           /* TCSETS, TCSETSW, TCSETSF */
            return 0;
        default:
            return -ENOTTY;
    }
}

static int sys_uname(unsigned int ubuf) {
    char u[6][65];
    memset(u, 0, sizeof(u));
    memcpy(u[0], "Simorgh", 8);
    memcpy(u[1], "simorgh", 8);
    memcpy(u[2], "0.6.0", 6);
    memcpy(u[3], "#1", 3);
    memcpy(u[4], "i686", 5);
    return copy_out(ubuf, u, sizeof(u));
}

static unsigned int unknown_count = 0;

void syscall_dispatch(regs_t *r) {
    unsigned int a = r->ebx, b = r->ecx, c = r->edx, d = r->esi, e = r->edi, f = r->ebp;
    int rc;

    switch (r->eax) {
    case SYS_exit:
    case SYS_exit_group:
        proc_exit((int)((a & 0xFF) << 8));
    case SYS_fork:
    case SYS_vfork:          rc = proc_fork(r); break;
    case SYS_clone:          rc = (a & 0xFF) == 17 ? proc_fork(r) : -ENOSYS; break;   /* plain fork only */
    case SYS_read:           rc = sys_read((int)a, b, c); break;
    case SYS_write:          rc = sys_write((int)a, b, c); break;
    case SYS_readv:          rc = sys_rwv((int)a, b, c, 0); break;
    case SYS_writev:         rc = sys_rwv((int)a, b, c, 1); break;
    case SYS_open:           rc = sys_open(a, (int)b, c); break;
    case SYS_close:          rc = vfs_close((int)a); break;
    case SYS_waitpid:        rc = sys_wait4((int)a, b, (int)c); break;
    case SYS_wait4:          rc = sys_wait4((int)a, b, (int)c); break;
    case SYS_unlink:         rc = sys_path_op(a, 2, 0); break;
    case SYS_execve:         rc = sys_execve(r, a, b, c); break;
    case SYS_chdir:          rc = sys_chdir(a); break;
    case SYS_time: {
        unsigned int t = now_epoch();
        rc = (int)t;
        if (a && copy_out(a, &t, 4) < 0) rc = -EFAULT;
        break;
    }
    case SYS_lseek:          rc = vfs_lseek((int)a, (int)b, (int)c); break;
    case SYS__llseek:        rc = sys_llseek((int)a, b, c, d, (int)e); break;
    case SYS_getpid:
    case SYS_gettid:         rc = current->pid; break;
    case SYS_getppid:        rc = current->ppid; break;
    case SYS_getuid:
    case SYS_geteuid:
    case SYS_getuid32:
    case SYS_geteuid32:      rc = current->uid; break;
    case SYS_getgid:
    case SYS_getegid:
    case SYS_getgid32:
    case SYS_getegid32:      rc = current->gid; break;
    case SYS_access:         rc = sys_path_op(a, 3, b); break;
    case SYS_kill:           rc = proc_kill((int)a, (int)b); break;
    case SYS_mkdir:          rc = sys_path_op(a, 0, b); break;
    case SYS_rmdir:          rc = sys_path_op(a, 1, 0); break;
    case SYS_chmod:          rc = sys_path_op(a, 4, b); break;
    case SYS_chown:
    case SYS_lchown:
    case SYS_chown32:
    case SYS_lchown32:       rc = sys_chown(a, b, c); break;
    case SYS_dup:            rc = vfs_dup((int)a); break;
    case SYS_dup2:           rc = vfs_dup2((int)a, (int)b); break;
    case SYS_dup3:           rc = vfs_dup2((int)a, (int)b); break;
    case SYS_pipe:
    case SYS_pipe2:          rc = sys_pipe(a); break;
    case SYS_brk:            rc = (int)sys_brk(a); break;
    case SYS_ioctl:          rc = sys_ioctl((int)a, b, c); break;
    case SYS_umask:          rc = current->umask; current->umask = (int)(a & 0777); break;
    case SYS_gettimeofday: {
        unsigned int ms = timer_ms();
        unsigned int tv[2] = { rtc_boot_epoch() + ms / 1000, (ms % 1000) * 1000u };
        rc = a ? copy_out(a, tv, 8) : 0;
        break;
    }
    case SYS_munmap:         rc = sys_munmap(a, b); break;
    case SYS_mprotect:       rc = sys_mprotect(a, b, c); break;
    case SYS_uname:          rc = sys_uname(a); break;
    case SYS_sched_yield:    schedule(); rc = 0; break;
    case SYS_nanosleep:      rc = sys_nanosleep(a, b); break;
    case SYS_rt_sigaction: {
        static const unsigned char zero[20] = { 0 };
        rc = (c && uok(c, 20, 1)) ? copy_out(c, zero, 20) : 0;
        break;
    }
    case SYS_rt_sigprocmask: {
        static const unsigned char zero[8] = { 0 };
        rc = (c && uok(c, 8, 1)) ? copy_out(c, zero, 8) : 0;
        break;
    }
    case SYS_getcwd:         rc = sys_getcwd(a, b); break;
    case SYS_ugetrlimit: {
        unsigned int lim[2] = { USER_STACK_MAX, 0xFFFFFFFFu };
        rc = copy_out(b, lim, 8);
        break;
    }
    case SYS_mmap2:          rc = sys_mmap2(a, b, d, (int)e, f); break;
    case SYS_stat64:
    case SYS_lstat64:        rc = sys_stat(a, b); break;
    case SYS_fstat64:        rc = sys_fstat((int)a, b); break;
    case SYS_getdents64:     rc = sys_getdents64((int)a, b, c); break;
    case SYS_fcntl64:        rc = sys_fcntl((int)a, (int)b, c); break;
    case SYS_futex:          rc = ((b & 0x7F) == 1) ? 0 : -EAGAIN; break;
    case SYS_set_thread_area: rc = sys_set_thread_area(a); break;
    case SYS_set_tid_address: rc = current->pid; break;
    case SYS_clock_gettime:  rc = sys_clock_gettime((int)a, b, 0); break;
    case SYS_clock_gettime64: rc = sys_clock_gettime((int)a, b, 1); break;
    default:
        if (unknown_count++ < 16) {
            print("[kernel] "); print(current->name);
            print(": unimplemented system call "); print_dec(r->eax); print("\n");
        }
        rc = -ENOSYS;
        break;
    }
    r->eax = (unsigned int)rc;
}
