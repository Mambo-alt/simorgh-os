#include "disk.h"
#include "screen.h"

static inline unsigned char inb(unsigned short port) {
    unsigned char ret;
    __asm__ volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void outb(unsigned short port, unsigned char val) {
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline unsigned short inw(unsigned short port) {
    unsigned short ret;
    __asm__ volatile ("inw %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void outw(unsigned short port, unsigned short val) {
    __asm__ volatile ("outw %0, %1" : : "a"(val), "Nd"(port));
}

static int ata_wait_bsy(void) {
    unsigned int timeout = 1000000;
    while (inb(0x1F7) & 0x80) {
        if (--timeout == 0) return -1;
    }
    return 0;
}

static int ata_wait_drq(void) {
    unsigned int timeout = 1000000;
    while (!(inb(0x1F7) & 0x08)) {
        if (inb(0x1F7) & 0x01) return -1;
        if (--timeout == 0) return -1;
    }
    return 0;
}

/* Pick drive 0 (primary master) or 1 (primary slave) on the 0x1F0 channel.
   After switching drives the controller needs ~400ns to settle, so we read
   the status port 4 times (each read takes about 100ns). */
static void ata_select(unsigned int drive, unsigned int lba) {
    outb(0x1F6, (unsigned char)(0xE0 | ((drive & 1) << 4) | ((lba >> 24) & 0x0F)));
    for (int i = 0; i < 4; i++) inb(0x1F7);
}

int ata_read_sector_dev(unsigned int drive, unsigned int lba, unsigned char *buffer) {
    if (ata_wait_bsy() != 0) return -1;

    ata_select(drive, lba);
    if (ata_wait_bsy() != 0) return -1;
    outb(0x1F2, 1);
    outb(0x1F3, (unsigned char)lba);
    outb(0x1F4, (unsigned char)(lba >> 8));
    outb(0x1F5, (unsigned char)(lba >> 16));
    outb(0x1F7, 0x20);

    if (ata_wait_bsy() != 0) return -1;
    if (ata_wait_drq() != 0) return -1;

    for (int i = 0; i < 256; i++) {
        unsigned short data = inw(0x1F0);
        buffer[i * 2] = (unsigned char)data;
        buffer[i * 2 + 1] = (unsigned char)(data >> 8);
    }
    return 0;
}

int ata_write_sector_dev(unsigned int drive, unsigned int lba, unsigned char *buffer) {
    if (ata_wait_bsy() != 0) return -1;

    ata_select(drive, lba);
    if (ata_wait_bsy() != 0) return -1;
    outb(0x1F2, 1);
    outb(0x1F3, (unsigned char)lba);
    outb(0x1F4, (unsigned char)(lba >> 8));
    outb(0x1F5, (unsigned char)(lba >> 16));
    outb(0x1F7, 0x30);

    if (ata_wait_bsy() != 0) return -1;
    if (ata_wait_drq() != 0) return -1;

    for (int i = 0; i < 256; i++) {
        unsigned short data = buffer[i * 2] | (buffer[i * 2 + 1] << 8);
        outw(0x1F0, data);
    }

    if (ata_wait_bsy() != 0) return -1;
    return 0;
}

/* ATA CACHE FLUSH (0xE7): forces the drive to write its cache to the platter.
   Returns 0 on success, -1 on timeout or drive error. */
int ata_flush_dev(unsigned int drive) {
    if (ata_wait_bsy() != 0) return -1;

    ata_select(drive, 0);
    if (ata_wait_bsy() != 0) return -1;
    outb(0x1F7, 0xE7);

    if (ata_wait_bsy() != 0) return -1;

    /* bit 0 = ERR, bit 5 = DF (device fault) */
    if (inb(0x1F7) & 0x21) return -1;
    return 0;
}

/* ATA IDENTIFY (0xEC): asks the drive how many sectors it has (28-bit LBA).
   Returns 0 and fills *sectors, or -1 if there is no such drive. */
int ata_sector_count_dev(unsigned int drive, unsigned int *sectors) {
    if (ata_wait_bsy() != 0) return -1;
    ata_select(drive, 0);
    if (inb(0x1F7) == 0xFF) return -1;                 /* floating bus: nothing is connected */
    if (ata_wait_bsy() != 0) return -1;
    outb(0x1F2, 0);
    outb(0x1F3, 0);
    outb(0x1F4, 0);
    outb(0x1F5, 0);
    outb(0x1F7, 0xEC);
    if (inb(0x1F7) == 0) return -1;                    /* no drive answered */
    if (ata_wait_bsy() != 0) return -1;
    if (inb(0x1F4) || inb(0x1F5)) return -1;           /* not an ATA disk (ATAPI etc.) */
    if (ata_wait_drq() != 0) return -1;

    unsigned short id[256];
    for (int i = 0; i < 256; i++) id[i] = inw(0x1F0);
    *sectors = (unsigned int)id[60] | ((unsigned int)id[61] << 16);
    return *sectors ? 0 : -1;
}

/* The old calls keep working: they always use drive 0 (the system disk). */
int ata_read_sector(unsigned int lba, unsigned char *buffer)  { return ata_read_sector_dev(0, lba, buffer); }
int ata_write_sector(unsigned int lba, unsigned char *buffer) { return ata_write_sector_dev(0, lba, buffer); }
int ata_flush(void)                                           { return ata_flush_dev(0); }

/* bdtest: checks that both drives can be read, and that switching between
   them works. Drive 1 must be an ext2 image (superblock magic 0xEF53 at
   byte 1024+56). Drive 0 must have the boot signature 0x55 0xAA. */
void bd_selftest(void) {
    static unsigned char buf[512];
    int ok = 1;

    if (ata_read_sector_dev(1, 2, buf) != 0) {
        print("bdtest: FAIL - cannot read drive 1 (is ext2.img attached?)\n");
        return;
    }
    if (buf[56] == 0x53 && buf[57] == 0xEF) {
        print("bdtest: drive 1 has an ext2 superblock\n");
    } else {
        print("bdtest: FAIL - drive 1 has no ext2 magic\n");
        ok = 0;
    }

    if (ata_read_sector_dev(0, 0, buf) != 0) {
        print("bdtest: FAIL - cannot read drive 0 after switching\n");
        return;
    }
    if (buf[510] == 0x55 && buf[511] == 0xAA) {
        print("bdtest: drive 0 boot sector ok after switching back\n");
    } else {
        print("bdtest: FAIL - drive 0 boot signature missing\n");
        ok = 0;
    }

    print(ok ? "bdtest: PASSED\n" : "bdtest: FAILED\n");
}
