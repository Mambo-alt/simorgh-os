#ifndef TIMER_H
#define TIMER_H

/* Time source based on reading the PIT (no interrupts needed).
   The counter is only tracked while timer_ticks() is being called, so call it
   at least every ~50 ms (any wait loop does). One tick = 1/1193182 second. */

#define TIMER_TICKS_PER_MS 1193u

void timer_init(void);
unsigned int timer_ticks(void);
unsigned int timer_ms(void);
unsigned int timer_us_since(unsigned int start_ticks);

#endif
