#ifndef RTC_H
#define RTC_H

/* The CMOS real-time clock: wall-clock time at boot and a 128 Hz interrupt
   that drives preemptive scheduling. */

void         rtc_init(void);                 /* reads the time, starts the periodic interrupt */
void         rtc_irq_ack(void);              /* call from the interrupt handler */
unsigned int rtc_boot_epoch(void);           /* seconds since 1970-01-01 at boot (UTC as the BIOS keeps it) */

#define RTC_HZ 128

#endif
