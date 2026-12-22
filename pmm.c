#include "pmm.h"
#include "mem.h"
#include "screen.h"
#include "fmt.h"

#define PMM_BASE    0x01100000u                 /* the heap owns 1 MiB .. 17 MiB */
#define MAX_FRAMES  (KERNEL_DIRECT_MAX / PAGE_SIZE)

struct e820_entry {
    unsigned int base_lo, base_hi;
    unsigned int len_lo, len_hi;
    unsigned int type;
    unsigned int attr;
};

static unsigned char bitmap[MAX_FRAMES / 8];    /* 1 = in use */
static unsigned int  free_count = 0;
static unsigned int  total_count = 0;
static unsigned int  hint = 0;

static void frame_free_mark(unsigned int frame) {
    if (bitmap[frame >> 3] & (1u << (frame & 7))) {
        bitmap[frame >> 3] &= (unsigned char)~(1u << (frame & 7));
        free_count++;
        total_count++;
    }
}

static void add_range(unsigned int start, unsigned int end) {
    if (start < PMM_BASE) start = PMM_BASE;
    if (end > KERNEL_DIRECT_MAX) end = KERNEL_DIRECT_MAX;
    start = (start + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    end &= ~(PAGE_SIZE - 1);
    for (unsigned int a = start; a < end; a += PAGE_SIZE) frame_free_mark(a / PAGE_SIZE);
}

void pmm_init(void) {
    for (unsigned int i = 0; i < sizeof(bitmap); i++) bitmap[i] = 0xFF;
    free_count = total_count = 0;

    unsigned int count = *(volatile unsigned int *)P2V(E820_COUNT_ADDR) & 0xFFFF;
    struct e820_entry *e = (struct e820_entry *)P2V(E820_ENTRIES_ADDR);
    if (count > E820_MAX) count = 0;

    for (unsigned int i = 0; i < count; i++) {
        if (e[i].type != 1 || e[i].base_hi != 0) continue;       /* usable RAM below 4 GiB only */
        unsigned int start = e[i].base_lo;
        unsigned int end = (e[i].len_hi != 0 || e[i].base_lo + e[i].len_lo < start)
                           ? 0xFFFFFFFFu : e[i].base_lo + e[i].len_lo;
        add_range(start, end);
    }

    if (free_count == 0) {                                       /* no BIOS map: assume 64 MiB */
        print("Memory: no BIOS memory map, assuming 64 MB\n");
        add_range(PMM_BASE, 64u * 1024 * 1024);
    }

    print("Memory: ");
    print_dec(free_count * (PAGE_SIZE / 1024) / 1024);
    print(" MB free for programs");
    if (count) { print(" (BIOS map, "); print_dec(count); print(" entries)"); }
    print("\n");
}

unsigned int pmm_alloc(void) {
    unsigned int n = MAX_FRAMES;
    for (unsigned int i = 0; i < n; i++) {
        unsigned int f = (hint + i) % n;
        if (bitmap[f >> 3] == 0xFF) {                            /* skip full bytes quickly */
            i += 7 - (f & 7);
            continue;
        }
        if (!(bitmap[f >> 3] & (1u << (f & 7)))) {
            bitmap[f >> 3] |= (unsigned char)(1u << (f & 7));
            free_count--;
            hint = f + 1;
            return f * PAGE_SIZE;
        }
    }
    return 0;
}

unsigned int pmm_alloc_zero(void) {
    unsigned int p = pmm_alloc();
    if (!p) return 0;
    unsigned int *q = (unsigned int *)P2V(p);
    for (unsigned int i = 0; i < PAGE_SIZE / 4; i++) q[i] = 0;
    return p;
}

void pmm_free(unsigned int phys) {
    unsigned int f = phys / PAGE_SIZE;
    if ((phys & (PAGE_SIZE - 1)) || phys < PMM_BASE || f >= MAX_FRAMES) {
        print("pmm_free: bad address\n");
        return;
    }
    if (!(bitmap[f >> 3] & (1u << (f & 7)))) {
        print("pmm_free: frame already free\n");
        return;
    }
    bitmap[f >> 3] &= (unsigned char)~(1u << (f & 7));
    free_count++;
    if (f < hint) hint = f;
}

unsigned int pmm_free_frames(void) { return free_count; }
unsigned int pmm_total_frames(void) { return total_count; }
