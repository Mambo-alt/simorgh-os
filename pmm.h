#ifndef PMM_H
#define PMM_H

/* Physical memory manager: hands out 4 KiB frames of RAM that the kernel heap
   does not use (everything above 17 MiB that the BIOS says is usable). */

void         pmm_init(void);
unsigned int pmm_alloc(void);          /* physical address of a frame, 0 when out of memory */
unsigned int pmm_alloc_zero(void);     /* same, filled with zeros */
void         pmm_free(unsigned int phys);
unsigned int pmm_free_frames(void);
unsigned int pmm_total_frames(void);

#endif
