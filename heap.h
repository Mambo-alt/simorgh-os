#ifndef HEAP_H
#define HEAP_H

#include <stddef.h>

/* Kernel heap: first-fit allocator with block splitting and merging.
   All blocks are 16-byte aligned. Returns 0 when memory is not available. */

int   heap_init(void);                    /* 0 = ok, -1 = failed */
void *kmalloc(size_t size);
void *kcalloc(size_t count, size_t size); /* zero-filled */
void *krealloc(void *ptr, size_t size);
void  kfree(void *ptr);

unsigned int heap_used_bytes(void);
void  heap_print_info(void);              /* 'heap' command */
void  heap_selftest(void);                /* 'heaptest' command */

#endif
