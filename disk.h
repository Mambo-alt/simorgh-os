#ifndef DISK_H
#define DISK_H

int ata_read_sector(unsigned int lba, unsigned char *buffer);
int ata_write_sector(unsigned int lba, unsigned char *buffer);
int ata_flush(void);

/* drive 0 = primary master (system disk), drive 1 = primary slave */
int ata_read_sector_dev(unsigned int drive, unsigned int lba, unsigned char *buffer);
int ata_write_sector_dev(unsigned int drive, unsigned int lba, unsigned char *buffer);
int ata_flush_dev(unsigned int drive);
int ata_sector_count_dev(unsigned int drive, unsigned int *sectors);   /* size of a drive in 512-byte sectors */
void bd_selftest(void);

#endif
