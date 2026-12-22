#include "vmm.h"
#include "pmm.h"
#include "mem.h"
#include "screen.h"
#include "fmt.h"

extern unsigned int boot_pd[];                     /* kernel_entry.asm */

#define KERNEL_PDE_FIRST (KERNEL_VBASE >> 22)      /* 768 */

static unsigned int *kernel_pd;

static inline void invlpg(unsigned int va) {
    __asm__ volatile ("invlpg (%0)" : : "r"(va) : "memory");
}

unsigned int vmm_current(void) {
    unsigned int v;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(v));
    return v;
}

void vmm_switch(unsigned int pgdir) {
    __asm__ volatile ("mov %0, %%cr3" : : "r"(pgdir) : "memory");
}

unsigned int vmm_kernel_pgdir(void) { return V2P(kernel_pd); }

void vmm_init(void) {
    kernel_pd = boot_pd;
    for (int i = 0; i < 4; i++) kernel_pd[i] = 0;     /* the identity map was only for booting */
    vmm_switch(V2P(kernel_pd));
}

unsigned int vmm_new_pgdir(void) {
    unsigned int p = pmm_alloc_zero();
    if (!p) return 0;
    unsigned int *pd = (unsigned int *)P2V(p);
    for (unsigned int i = KERNEL_PDE_FIRST; i < 1024; i++) pd[i] = kernel_pd[i];
    return p;
}

static unsigned int *page_table(unsigned int pgdir, unsigned int va, int create) {
    unsigned int *pd = (unsigned int *)P2V(pgdir);
    unsigned int idx = va >> 22;
    if (!(pd[idx] & PTE_P)) {
        if (!create) return 0;
        unsigned int f = pmm_alloc_zero();
        if (!f) return 0;
        pd[idx] = f | PTE_P | PTE_W | PTE_U;
    }
    return (unsigned int *)P2V(pd[idx] & ~0xFFFu);
}

int vmm_map(unsigned int pgdir, unsigned int va, unsigned int pa, unsigned int flags) {
    if (va >= USER_TOP) return -1;
    unsigned int *pt = page_table(pgdir, va, 1);
    if (!pt) return -1;
    pt[(va >> 12) & 0x3FF] = (pa & ~0xFFFu) | (flags & 0xFFFu) | PTE_P;
    if (vmm_current() == pgdir) invlpg(va);
    return 0;
}

int vmm_map_new(unsigned int pgdir, unsigned int va, unsigned int flags) {
    unsigned int f = pmm_alloc_zero();
    if (!f) return -1;
    if (vmm_map(pgdir, va, f, flags) < 0) { pmm_free(f); return -1; }
    return 0;
}

unsigned int vmm_pte(unsigned int pgdir, unsigned int va) {
    if (va >= USER_TOP) return 0;
    unsigned int *pt = page_table(pgdir, va, 0);
    if (!pt) return 0;
    unsigned int e = pt[(va >> 12) & 0x3FF];
    return (e & PTE_P) ? e : 0;
}

void vmm_unmap(unsigned int pgdir, unsigned int va, int free_frame) {
    if (va >= USER_TOP) return;
    unsigned int *pt = page_table(pgdir, va, 0);
    if (!pt) return;
    unsigned int e = pt[(va >> 12) & 0x3FF];
    if (!(e & PTE_P)) return;
    pt[(va >> 12) & 0x3FF] = 0;
    if (free_frame) pmm_free(e & ~0xFFFu);
    if (vmm_current() == pgdir) invlpg(va);
}

void vmm_free_user(unsigned int pgdir) {
    unsigned int *pd = (unsigned int *)P2V(pgdir);
    for (unsigned int i = 0; i < KERNEL_PDE_FIRST; i++) {
        if (!(pd[i] & PTE_P)) continue;
        unsigned int *pt = (unsigned int *)P2V(pd[i] & ~0xFFFu);
        for (unsigned int j = 0; j < 1024; j++) {
            if (pt[j] & PTE_P) pmm_free(pt[j] & ~0xFFFu);
        }
        pmm_free(pd[i] & ~0xFFFu);
        pd[i] = 0;
    }
    if (vmm_current() == pgdir) vmm_switch(pgdir);          /* flush the TLB */
}

void vmm_free_pgdir(unsigned int pgdir) {
    vmm_free_user(pgdir);
    pmm_free(pgdir);
}

int vmm_clone_user(unsigned int src, unsigned int dst) {
    unsigned int *spd = (unsigned int *)P2V(src);
    for (unsigned int i = 0; i < KERNEL_PDE_FIRST; i++) {
        if (!(spd[i] & PTE_P)) continue;
        unsigned int *spt = (unsigned int *)P2V(spd[i] & ~0xFFFu);
        for (unsigned int j = 0; j < 1024; j++) {
            if (!(spt[j] & PTE_P)) continue;
            unsigned int va = (i << 22) | (j << 12);
            unsigned int f = pmm_alloc();
            if (!f) return -1;
            unsigned int *s = (unsigned int *)P2V(spt[j] & ~0xFFFu);
            unsigned int *d = (unsigned int *)P2V(f);
            for (unsigned int k = 0; k < PAGE_SIZE / 4; k++) d[k] = s[k];
            if (vmm_map(dst, va, f, spt[j] & 0xFFFu) < 0) { pmm_free(f); return -1; }
        }
    }
    return 0;
}

/* are all pages of [va, va+len) mapped for user access (and writable if `write`)? */
int vmm_check_user(unsigned int pgdir, unsigned int va, unsigned int len, int write) {
    if (len == 0) return 1;
    if (va >= USER_TOP || len > USER_TOP - va) return 0;
    unsigned int first = va & ~0xFFFu;
    unsigned int last = (va + len - 1) & ~0xFFFu;
    for (unsigned int a = first; ; a += PAGE_SIZE) {
        unsigned int e = vmm_pte(pgdir, a);
        if (!e || !(e & PTE_U)) return 0;
        if (write && !(e & PTE_W)) return 0;
        if (a == last) break;
    }
    return 1;
}

/* ---------- self-test ---------- */

static int fail_count;

static void check(int cond, const char *what) {
    print("  ");
    print(cond ? "ok    " : "FAIL  ");
    print(what);
    print("\n");
    if (!cond) fail_count++;
}

void vmm_selftest(void) {
    fail_count = 0;
    unsigned int free0 = pmm_free_frames();
    print("Memory self-test:\n");

    unsigned int a = pmm_alloc(), b = pmm_alloc(), c = pmm_alloc_zero();
    check(a && b && c && a != b && b != c && a != c, "three different frames");
    check(!(a & 0xFFF) && a >= 0x01100000u, "frames are page aligned and above the heap");
    {
        unsigned int *q = (unsigned int *)P2V(c);
        int zero = 1;
        for (int i = 0; i < 1024; i++) if (q[i]) zero = 0;
        check(zero, "pmm_alloc_zero gives zeroed memory");
    }
    pmm_free(a); pmm_free(b); pmm_free(c);
    check(pmm_free_frames() == free0, "frames are returned");

    unsigned int pd1 = vmm_new_pgdir();
    check(pd1 != 0, "new page directory");
    check(vmm_map_new(pd1, 0x08048000, PTE_W | PTE_U) == 0, "map a page at 0x08048000");
    check(vmm_map_new(pd1, 0x08049000, PTE_U) == 0, "map a read-only page at 0x08049000");
    check(vmm_check_user(pd1, 0x08048000, 4096, 1), "writable page passes the user check");
    check(!vmm_check_user(pd1, 0x08049000, 4, 1) && vmm_check_user(pd1, 0x08049000, 4, 0),
          "read-only page passes only for reading");
    check(!vmm_check_user(pd1, 0x0804A000, 4, 0), "unmapped page fails the user check");
    check(!vmm_check_user(pd1, 0xC0000000u, 4, 0), "kernel address fails the user check");
    check(!vmm_check_user(pd1, 0x08049FFE, 8, 0) && vmm_check_user(pd1, 0x08048FFE, 8, 0), "range that runs into an unmapped page fails");

    unsigned int pa = vmm_pte(pd1, 0x08048000) & ~0xFFFu;
    *(unsigned int *)P2V(pa) = 0xDEADBEEF;

    unsigned int pd2 = vmm_new_pgdir();
    check(pd2 != 0 && vmm_clone_user(pd1, pd2) == 0, "clone the address space");
    unsigned int pb = vmm_pte(pd2, 0x08048000) & ~0xFFFu;
    check(pb != 0 && pb != pa && *(unsigned int *)P2V(pb) == 0xDEADBEEF, "clone has its own copy of the data");
    *(unsigned int *)P2V(pa) = 1;
    check(*(unsigned int *)P2V(pb) == 0xDEADBEEF, "changing the original leaves the clone alone");

    /* the kernel half is shared */
    check(((unsigned int *)P2V(pd2))[768] == ((unsigned int *)P2V(pd1))[768], "kernel mappings are shared");

    vmm_unmap(pd1, 0x08048000, 1);
    check(vmm_pte(pd1, 0x08048000) == 0, "unmap removes the page");

    vmm_free_pgdir(pd1);
    vmm_free_pgdir(pd2);
    check(pmm_free_frames() == free0, "no frames leaked");

    print(fail_count ? "Memory self-test: FAILED\n" : "Memory self-test: PASSED\n");
}
