#include "rtc.h"
#include "io.h"

static unsigned int boot_epoch = 0;

static unsigned char cmos_read(unsigned char reg) {
    outb(0x70, reg);
    return inb(0x71);
}

static int update_in_progress(void) {
    return cmos_read(0x0A) & 0x80;
}

static unsigned int bcd(unsigned int v) {
    return (v & 0x0F) + ((v >> 4) * 10);
}

/* days since 1970-01-01 for a civil date */
static unsigned int days_from_civil(unsigned int y, unsigned int m, unsigned int d) {
    y -= (m <= 2);
    unsigned int era = y / 400;
    unsigned int yoe = y - era * 400;
    unsigned int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void rtc_init(void) {
    unsigned int sec, min, hour, day, mon, year;
    int guard = 0;

    while (update_in_progress() && guard++ < 100000) { }
    sec = cmos_read(0x00); min = cmos_read(0x02); hour = cmos_read(0x04);
    day = cmos_read(0x07); mon = cmos_read(0x08); year = cmos_read(0x09);
    unsigned char regb = cmos_read(0x0B);

    if (!(regb & 0x04)) {                    /* values are BCD */
        sec = bcd(sec); min = bcd(min);
        hour = bcd(hour & 0x7F) | (hour & 0x80);
        day = bcd(day); mon = bcd(mon); year = bcd(year);
    }
    if (!(regb & 0x02) && (hour & 0x80)) {   /* 12-hour clock, PM */
        hour = ((hour & 0x7F) % 12) + 12;
    }
    year += 2000;

    boot_epoch = days_from_civil(year, mon, day) * 86400 + hour * 3600 + min * 60 + sec;

    /* periodic interrupt at 128 Hz (rate 9), IRQ 8 */
    outb(0x70, 0x8A);
    unsigned char a = inb(0x71);
    outb(0x70, 0x8A);
    outb(0x71, (unsigned char)((a & 0xF0) | 0x09));
    outb(0x70, 0x8B);
    unsigned char b = inb(0x71);
    outb(0x70, 0x8B);
    outb(0x71, (unsigned char)(b | 0x40));
    outb(0x70, 0x0C);
    inb(0x71);
}

void rtc_irq_ack(void) {
    outb(0x70, 0x0C);                        /* reading register C re-arms the interrupt */
    inb(0x71);
}

unsigned int rtc_boot_epoch(void) { return boot_epoch; }
