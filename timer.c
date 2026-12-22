#include "timer.h"
#include "io.h"

static unsigned int last_count = 0;
static unsigned int total_ticks = 0;

static unsigned int pit_read(void) {
    outb(0x43, 0x00);                 /* latch channel 0 */
    unsigned int lo = inb(0x40);
    unsigned int hi = inb(0x40);
    return lo | (hi << 8);
}

void timer_init(void) {
    outb(0x43, 0x34);                 /* channel 0, lo/hi byte, mode 2 */
    outb(0x40, 0x00);                 /* reload = 65536 */
    outb(0x40, 0x00);
    last_count = pit_read();
    total_ticks = 0;
}

unsigned int timer_ticks(void) {
    unsigned int flags, result;
    /* the clock interrupt also calls this, so keep it atomic */
    __asm__ volatile ("pushf; pop %0; cli" : "=r"(flags) : : "memory");
    unsigned int cur = pit_read();
    total_ticks += (last_count - cur) & 0xFFFF;
    last_count = cur;
    result = total_ticks;
    __asm__ volatile ("push %0; popf" : : "r"(flags) : "memory", "cc");
    return result;
}

unsigned int timer_ms(void) {
    return timer_ticks() / TIMER_TICKS_PER_MS;
}

unsigned int timer_us_since(unsigned int start_ticks) {
    unsigned int delta = timer_ticks() - start_ticks;
    if (delta > 4000000u) return (delta / TIMER_TICKS_PER_MS) * 1000u;
    return (delta * 1000u) / TIMER_TICKS_PER_MS;
}
