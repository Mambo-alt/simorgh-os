#ifndef VMM_H
#define VMM_H

/* Virtual memory: one page directory per process. The upper 1 GB (kernel) is the
   same in every directory; the lower 3 GB belongs to the process. */

#define PTE_P 0x001u
#define PTE_W 0x002u
#define PTE_U 0x004u

void         vmm_init(void);                       /* drops the boot identity mapping */
unsigned int vmm_new_pgdir(void);                  /* physical address, 0 on failure */
void         vmm_free_pgdir(unsigned int pgdir);   /* frees all user pages too */
void         vmm_free_user(unsigned int pgdir);    /* only the user half */
unsigned int vmm_kernel_pgdir(void);

int          vmm_map(unsigned int pgdir, unsigned int va, unsigned int pa, unsigned int flags);
int          vmm_map_new(unsigned int pgdir, unsigned int va, unsigned int flags);  /* zeroed page */
void         vmm_unmap(unsigned int pgdir, unsigned int va, int free_frame);
unsigned int vmm_pte(unsigned int pgdir, unsigned int va);     /* 0 when not mapped */

int          vmm_clone_user(unsigned int src, unsigned int dst);   /* deep copy for fork */
int          vmm_check_user(unsigned int pgdir, unsigned int va, unsigned int len, int write);

void         vmm_switch(unsigned int pgdir);
unsigned int vmm_current(void);

void         vmm_selftest(void);                   /* 'memtest' command */

#endif
