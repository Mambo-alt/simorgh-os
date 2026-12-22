#ifndef ELF_H
#define ELF_H

typedef struct {
    unsigned int entry;          /* where the program starts */
    unsigned int sp;             /* initial stack pointer (points at argc) */
    unsigned int brk;            /* first address after the program image */
    unsigned int stack_low;      /* lowest mapped stack address */
    int          uid, gid;       /* put in the auxiliary vector */
} elf_image_t;

/* Loads a 32-bit x86 ELF executable (ET_EXEC) into the address space `pgdir`
   and builds its initial stack. Returns 0 or -errno; on failure the caller
   frees the address space. */
int elf_load(unsigned int pgdir, const char *path, char *const argv[], char *const envp[],
             elf_image_t *img);

#endif
