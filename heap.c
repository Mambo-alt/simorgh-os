#include "heap.h"
#include "screen.h"
#include "fmt.h"
#include "mem.h"

/* Heap lives at physical 1 MiB (above the kernel, the stack and the BIOS area).
   Size is fixed for now; real memory detection comes in a later step. */
#define HEAP_START   (KERNEL_VBASE + 0x00100000u)
#define HEAP_SIZE    0x01000000u          /* 16 MiB */
#define ALIGN        16u
#define BLOCK_MAGIC  0x51D0B10Cu

typedef struct block {
    unsigned int  size;      /* payload bytes, multiple of ALIGN */
    unsigned int  used;      /* 1 = allocated, 0 = free */
    unsigned int  magic;
    struct block *prev;      /* previous block in memory order (0 = first) */
} block_t;                   /* 16 bytes, so payload stays 16-aligned */

#define HDR sizeof(block_t)

extern char _kernel_end[];

static block_t *heap_first = 0;
static unsigned int heap_end = 0;

static block_t *next_block(block_t *b) {
    unsigned int n = (unsigned int)b + HDR + b->size;
    return (n < heap_end) ? (block_t *)n : 0;
}

/* Is the byte at 1 MiB + x really different memory from x? (A20 line) */
static int a20_enabled(void) {
    volatile unsigned short *low  = (volatile unsigned short *)(KERNEL_VBASE + 0x00007DFEu);
    volatile unsigned short *high = (volatile unsigned short *)(KERNEL_VBASE + 0x00107DFEu);
    unsigned short saved_high = *high;
    unsigned short orig_low = *low;
    int ok;

    *high = (unsigned short)~orig_low;
    ok = (*low == orig_low);
    *high = saved_high;
    return ok;
}

int heap_init(void) {
    if ((unsigned int)_kernel_end > HEAP_START) {
        print("Heap: kernel is too big, it overlaps the heap\n");
        return -1;
    }
    if (!a20_enabled()) {
        print("Heap: A20 line is off, heap disabled\n");
        return -1;
    }

    heap_first = (block_t *)HEAP_START;
    heap_end   = HEAP_START + HEAP_SIZE;
    heap_first->size  = HEAP_SIZE - HDR;
    heap_first->used  = 0;
    heap_first->magic = BLOCK_MAGIC;
    heap_first->prev  = 0;
    return 0;
}

void *kmalloc(size_t size) {
    if (!heap_first || size == 0 || size > HEAP_SIZE) return 0;

    unsigned int need = ((unsigned int)size + ALIGN - 1) & ~(ALIGN - 1);

    for (block_t *b = heap_first; b; b = next_block(b)) {
        if (b->used || b->size < need) continue;

        /* split if the rest can hold a header and at least ALIGN bytes */
        if (b->size >= need + HDR + ALIGN) {
            block_t *rest = (block_t *)((unsigned int)b + HDR + need);
            rest->size  = b->size - need - HDR;
            rest->used  = 0;
            rest->magic = BLOCK_MAGIC;
            rest->prev  = b;
            block_t *after = next_block(rest);
            if (after) after->prev = rest;
            b->size = need;
        }
        b->used = 1;
        return (void *)((unsigned int)b + HDR);
    }
    return 0;
}

void kfree(void *ptr) {
    if (!ptr || !heap_first) return;

    unsigned int p = (unsigned int)ptr;
    if (p < HEAP_START + HDR || p >= heap_end || (p & (ALIGN - 1))) {
        print("kfree: bad pointer\n");
        return;
    }
    block_t *b = (block_t *)(p - HDR);
    if (b->magic != BLOCK_MAGIC) {
        print("kfree: corrupted or invalid block\n");
        return;
    }
    if (!b->used) {
        print("kfree: double free\n");
        return;
    }
    b->used = 0;

    /* merge with the next block */
    block_t *n = next_block(b);
    if (n && !n->used) {
        b->size += HDR + n->size;
        n->magic = 0;
        block_t *after = next_block(b);
        if (after) after->prev = b;
    }
    /* merge into the previous block */
    block_t *pv = b->prev;
    if (pv && !pv->used) {
        pv->size += HDR + b->size;
        b->magic = 0;
        block_t *after = next_block(pv);
        if (after) after->prev = pv;
    }
}

void *kcalloc(size_t count, size_t size) {
    if (count != 0 && size > HEAP_SIZE / count) return 0;   /* overflow */
    size_t total = count * size;
    unsigned char *p = (unsigned char *)kmalloc(total);
    if (!p) return 0;
    for (size_t i = 0; i < total; i++) p[i] = 0;
    return p;
}

void *krealloc(void *ptr, size_t size) {
    if (!ptr) return kmalloc(size);
    if (size == 0) { kfree(ptr); return 0; }

    block_t *b = (block_t *)((unsigned int)ptr - HDR);
    if (b->magic != BLOCK_MAGIC || !b->used) {
        print("krealloc: invalid block\n");
        return 0;
    }
    if (size <= b->size) return ptr;      /* already big enough */

    unsigned char *np = (unsigned char *)kmalloc(size);
    if (!np) return 0;                    /* old block stays valid */
    unsigned char *op = (unsigned char *)ptr;
    for (unsigned int i = 0; i < b->size; i++) np[i] = op[i];
    kfree(ptr);
    return np;
}

/* ---- info and self-test ---- */

typedef struct {
    unsigned int used_bytes, free_bytes, largest_free;
    unsigned int used_blocks, free_blocks;
} heap_stats_t;

static void heap_get_stats(heap_stats_t *s) {
    s->used_bytes = s->free_bytes = s->largest_free = 0;
    s->used_blocks = s->free_blocks = 0;
    for (block_t *b = heap_first; b; b = next_block(b)) {
        if (b->used) {
            s->used_bytes += b->size;
            s->used_blocks++;
        } else {
            s->free_bytes += b->size;
            s->free_blocks++;
            if (b->size > s->largest_free) s->largest_free = b->size;
        }
    }
}

unsigned int heap_used_bytes(void) {
    heap_stats_t s;
    if (!heap_first) return 0;
    heap_get_stats(&s);
    return s.used_bytes;
}

void heap_print_info(void) {
    if (!heap_first) { print("Heap is not available.\n"); return; }
    heap_stats_t s;
    heap_get_stats(&s);

    print("Heap at 0x"); print_hex(HEAP_START, 8);
    print(", size "); print_dec(HEAP_SIZE / 1024); print(" KB\n");
    print("  used: "); print_dec(s.used_bytes);
    print(" bytes in "); print_dec(s.used_blocks); print(" block(s)\n");
    print("  free: "); print_dec(s.free_bytes);
    print(" bytes in "); print_dec(s.free_blocks); print(" block(s)\n");
    print("  largest free block: "); print_dec(s.largest_free); print(" bytes\n");
}

static int fail_count;

static void check(int cond, const char *what) {
    print("  ");
    print(cond ? "ok    " : "FAIL  ");
    print(what);
    print("\n");
    if (!cond) fail_count++;
}

static int pattern_ok(const unsigned char *p, unsigned int n, unsigned char v) {
    for (unsigned int i = 0; i < n; i++) if (p[i] != v) return 0;
    return 1;
}

void heap_selftest(void) {
    if (!heap_first) { print("Heap is not available.\n"); return; }
    fail_count = 0;

    heap_stats_t before, after;
    heap_get_stats(&before);

    unsigned char *a = kmalloc(100);
    unsigned char *b = kmalloc(5000);
    unsigned char *c = kmalloc(1);
    check(a && b && c, "three allocations succeed");
    check(((unsigned int)a & 15) == 0 && ((unsigned int)b & 15) == 0 &&
          ((unsigned int)c & 15) == 0, "pointers are 16-byte aligned");

    for (int i = 0; i < 100; i++)  a[i] = 0xA1;
    for (int i = 0; i < 5000; i++) b[i] = 0xB2;
    c[0] = 0xC3;
    check(pattern_ok(a, 100, 0xA1) && pattern_ok(b, 5000, 0xB2) && c[0] == 0xC3,
          "blocks do not overlap");

    unsigned char *z = kcalloc(64, 4);
    check(z && pattern_ok(z, 256, 0), "kcalloc returns zeroed memory");

    unsigned char *r = krealloc(a, 3000);
    check(r && pattern_ok(r, 100, 0xA1), "krealloc keeps old data");

    check(kmalloc(HEAP_SIZE) == 0, "oversized request returns 0");

    kfree(b);
    kfree(c);
    kfree(z);
    kfree(r);
    heap_get_stats(&after);
    check(after.used_blocks == before.used_blocks &&
          after.free_blocks == before.free_blocks &&
          after.free_bytes  == before.free_bytes,
          "everything freed and merged back");

    print(fail_count ? "Heap self-test: FAILED\n" : "Heap self-test: PASSED\n");
}
