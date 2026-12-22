#include "elf.h"
#include "vfs.h"
#include "vmm.h"
#include "pmm.h"
#include "mem.h"
#include "proc.h"
#include "kerrno.h"
#include "kstring.h"

#define EI_NIDENT 16
#define PT_LOAD   1
#define PF_W      2
#define ET_EXEC   2
#define EM_386    3

#define MAX_PHDRS     16
#define MAX_ARGS      64
#define MAX_STR_BYTES (32 * 1024)

typedef struct {
    unsigned char e_ident[EI_NIDENT];
    unsigned short e_type, e_machine;
    unsigned int   e_version, e_entry, e_phoff, e_shoff, e_flags;
    unsigned short e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} elf_header_t;

typedef struct {
    unsigned int p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align;
} elf_phdr_t;

/* auxiliary vector types */
#define AT_NULL    0
#define AT_PHDR    3
#define AT_PHENT   4
#define AT_PHNUM   5
#define AT_PAGESZ  6
#define AT_BASE    7
#define AT_FLAGS   8
#define AT_ENTRY   9
#define AT_UID     11
#define AT_EUID    12
#define AT_GID     13
#define AT_EGID    14
#define AT_PLATFORM 15
#define AT_HWCAP   16
#define AT_CLKTCK  17
#define AT_SECURE  23
#define AT_RANDOM  25

static int read_exact(vnode_t *v, unsigned int off, void *buf, unsigned int n) {
    int r = v->ops->read(v, off, buf, n);
    return (r == (int)n) ? 0 : -ENOEXEC;
}

/* make sure every page of [start, end) is mapped */
static int map_range(unsigned int pgdir, unsigned int start, unsigned int end, int writable) {
    for (unsigned int a = start & ~(PAGE_SIZE - 1); a < end; a += PAGE_SIZE) {
        unsigned int pte = vmm_pte(pgdir, a);
        if (!pte) {
            if (vmm_map_new(pgdir, a, PTE_U | (writable ? PTE_W : 0)) < 0) return -ENOMEM;
        } else if (writable && !(pte & PTE_W)) {
            vmm_map(pgdir, a, pte & ~0xFFFu, (pte & 0xFFFu) | PTE_W);
        }
    }
    return 0;
}

/* write bytes into a user address space that is not the current one */
static int uwrite(unsigned int pgdir, unsigned int va, const void *src, unsigned int n) {
    const unsigned char *s = (const unsigned char *)src;
    while (n > 0) {
        unsigned int pte = vmm_pte(pgdir, va);
        if (!pte) return -EFAULT;
        unsigned int off = va & (PAGE_SIZE - 1);
        unsigned int c = PAGE_SIZE - off;
        if (c > n) c = n;
        memcpy((unsigned char *)P2V(pte & ~0xFFFu) + off, s, c);
        va += c; s += c; n -= c;
    }
    return 0;
}

static unsigned int rng = 0;
static unsigned int next_rand(void) {
    if (rng == 0) {
        unsigned int lo, hi;
        __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
        rng = lo ^ (hi << 9) ^ 0xA5A5A5A5u;
        if (rng == 0) rng = 1;
    }
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return rng;
}

static int build_stack(unsigned int pgdir, char *const argv[], char *const envp[],
                       elf_image_t *img, unsigned int phdr_va, unsigned int phnum) {
    unsigned int argc = 0, envc = 0, total = 0;
    unsigned int argu[MAX_ARGS], envu[MAX_ARGS];

    while (argv && argv[argc]) { total += (unsigned int)strlen(argv[argc]) + 1; argc++; if (argc >= MAX_ARGS) return -E2BIG; }
    while (envp && envp[envc]) { total += (unsigned int)strlen(envp[envc]) + 1; envc++; if (envc >= MAX_ARGS) return -E2BIG; }
    if (total > MAX_STR_BYTES) return -E2BIG;

    unsigned int top = USER_TOP;
    unsigned int low = top - USER_STACK_INIT;
    if (map_range(pgdir, low, top, 1) < 0) return -ENOMEM;
    img->stack_low = low;

    unsigned int sp = top;
    int r;

    sp -= 5;  unsigned int plat = sp;
    r = uwrite(pgdir, sp, "i686", 5); if (r < 0) return r;

    unsigned char rnd[16];
    for (int i = 0; i < 16; i += 4) { unsigned int v = next_rand(); memcpy(rnd + i, &v, 4); }
    sp -= 16; unsigned int rndp = sp;
    r = uwrite(pgdir, sp, rnd, 16); if (r < 0) return r;

    for (int i = (int)envc - 1; i >= 0; i--) {
        unsigned int len = (unsigned int)strlen(envp[i]) + 1;
        sp -= len; envu[i] = sp;
        r = uwrite(pgdir, sp, envp[i], len); if (r < 0) return r;
    }
    for (int i = (int)argc - 1; i >= 0; i--) {
        unsigned int len = (unsigned int)strlen(argv[i]) + 1;
        sp -= len; argu[i] = sp;
        r = uwrite(pgdir, sp, argv[i], len); if (r < 0) return r;
    }
    sp &= ~15u;

    unsigned int tab[1 + MAX_ARGS + 1 + MAX_ARGS + 1 + 40];
    unsigned int n = 0;
    tab[n++] = argc;
    for (unsigned int i = 0; i < argc; i++) tab[n++] = argu[i];
    tab[n++] = 0;
    for (unsigned int i = 0; i < envc; i++) tab[n++] = envu[i];
    tab[n++] = 0;

    #define AUX(t, v) do { tab[n++] = (t); tab[n++] = (v); } while (0)
    AUX(AT_PHDR, phdr_va);
    AUX(AT_PHENT, sizeof(elf_phdr_t));
    AUX(AT_PHNUM, phnum);
    AUX(AT_PAGESZ, PAGE_SIZE);
    AUX(AT_BASE, 0);
    AUX(AT_FLAGS, 0);
    AUX(AT_ENTRY, img->entry);
    AUX(AT_UID, (unsigned int)img->uid);
    AUX(AT_EUID, (unsigned int)img->uid);
    AUX(AT_GID, (unsigned int)img->gid);
    AUX(AT_EGID, (unsigned int)img->gid);
    AUX(AT_PLATFORM, plat);
    AUX(AT_HWCAP, 0);
    AUX(AT_CLKTCK, 100);
    AUX(AT_SECURE, 0);
    AUX(AT_RANDOM, rndp);
    AUX(AT_NULL, 0);
    #undef AUX

    sp -= n * 4;
    sp &= ~15u;
    r = uwrite(pgdir, sp, tab, n * 4);
    if (r < 0) return r;

    img->sp = sp;
    return 0;
}

int elf_load(unsigned int pgdir, const char *path, char *const argv[], char *const envp[],
             elf_image_t *img) {
    vnode_t *v;
    int r = vfs_resolve(path, &v);
    if (r < 0) return r;
    if (v->type != VFS_FILE) return -EACCES;
    r = vfs_permit(v, VFS_X | VFS_R);                 /* run = execute bit (and the file must be readable) */
    if (r < 0) return r;

    elf_header_t eh;
    if (read_exact(v, 0, &eh, sizeof(eh)) < 0) return -ENOEXEC;
    if (eh.e_ident[0] != 0x7F || eh.e_ident[1] != 'E' || eh.e_ident[2] != 'L' || eh.e_ident[3] != 'F')
        return -ENOEXEC;
    if (eh.e_ident[4] != 1 || eh.e_ident[5] != 1) return -ENOEXEC;       /* 32-bit, little endian */
    if (eh.e_type != ET_EXEC || eh.e_machine != EM_386) return -ENOEXEC;
    if (eh.e_phentsize != sizeof(elf_phdr_t) || eh.e_phnum == 0 || eh.e_phnum > MAX_PHDRS)
        return -ENOEXEC;

    elf_phdr_t ph[MAX_PHDRS];
    if (read_exact(v, eh.e_phoff, ph, eh.e_phnum * (unsigned int)sizeof(elf_phdr_t)) < 0) return -ENOEXEC;

    unsigned int image_end = 0, phdr_va = 0;

    for (unsigned int i = 0; i < eh.e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        unsigned int va = ph[i].p_vaddr, fsz = ph[i].p_filesz, msz = ph[i].p_memsz;
        if (msz < fsz) return -ENOEXEC;
        if (va < PAGE_SIZE || va >= MMAP_BOTTOM || msz > MMAP_BOTTOM - va) return -ENOEXEC;

        r = map_range(pgdir, va, va + msz, (ph[i].p_flags & PF_W) != 0);
        if (r < 0) return r;

        unsigned int pos = 0;
        while (pos < fsz) {
            unsigned int a = va + pos;
            unsigned int pte = vmm_pte(pgdir, a);
            if (!pte) return -ENOEXEC;
            unsigned int off = a & (PAGE_SIZE - 1);
            unsigned int c = PAGE_SIZE - off;
            if (c > fsz - pos) c = fsz - pos;
            if (read_exact(v, ph[i].p_offset + pos, (unsigned char *)P2V(pte & ~0xFFFu) + off, c) < 0)
                return -ENOEXEC;
            pos += c;
        }

        if (va + msz > image_end) image_end = va + msz;
        if (eh.e_phoff >= ph[i].p_offset && eh.e_phoff < ph[i].p_offset + fsz)
            phdr_va = va + (eh.e_phoff - ph[i].p_offset);
    }
    if (image_end == 0) return -ENOEXEC;

    img->entry = eh.e_entry;
    img->brk = (image_end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

    return build_stack(pgdir, argv, envp, img, phdr_va, eh.e_phnum);
}
