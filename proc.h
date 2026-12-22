#ifndef PROC_H
#define PROC_H

#include "vfs.h"
#include "trap.h"

/*
 * Processes. Process 0 is the kernel itself (the shell runs in it); every
 * other process has its own page directory, kernel stack and descriptor table.
 * The kernel is not preempted: a switch happens when a process blocks, exits,
 * or when the clock interrupt finds it running in user mode.
 */

#define MAX_PROCS       32
#define KSTACK_SIZE     8192
#define USER_STACK_MAX  (8u * 1024 * 1024)
#define USER_STACK_INIT (16u * PAGE_SIZE)
#define MMAP_TOP        0xB7000000u
#define MMAP_BOTTOM     0x40000000u

#include "mem.h"

typedef enum { P_UNUSED = 0, P_EMBRYO, P_READY, P_SLEEP, P_ZOMBIE } pstate_t;

typedef struct proc {
    int            pid, ppid;
    pstate_t       state;
    unsigned int   pgdir;                 /* physical address of the page directory */
    unsigned char *kstack;
    unsigned int   kstack_top, ksp;
    const void    *wait_chan;             /* what a sleeping process waits for */
    unsigned int   wake_ms;               /* also wake up at this time (0 = never) */
    int            exit_status;           /* Linux wait status */
    int            killed;                /* signal that will end the process */
    unsigned int   brk_start, brk;
    unsigned int   mmap_next;
    unsigned int   stack_low;
    unsigned int   tls_lo, tls_hi;        /* set_thread_area descriptor */
    int            uid, gid;
    int            umask;                 /* permission bits removed from new files */
    char           name[16];
    char           cwd[VFS_PATH_MAX];
    fdtable_t      files;
} proc_t;

extern proc_t *current;

void proc_init(void);
void schedule(void);
void proc_sleep(const void *chan);
void proc_sleep_ms(unsigned int ms);
void proc_wakeup(const void *chan);
void proc_tick(int from_user);                       /* clock interrupt */
int  proc_interrupted(void);

int  proc_spawn(const char *path, char *const argv[], int uid);          /* pid or -errno */
int  proc_run_foreground(const char *path, char *const argv[], int uid, int *status);
int  proc_fork(regs_t *r);
int  proc_exec(regs_t *r, const char *path, char *const argv[], char *const envp[]);
void proc_exit(int status) __attribute__((noreturn));
void proc_exit_signal(int sig) __attribute__((noreturn));
int  proc_kill(int pid, int sig);
int  proc_waitpid(int pid, int *status, int options);
int  proc_grow_stack(unsigned int addr, unsigned int esp);
void proc_reap_orphans(void);
int  proc_count(void);                               /* processes besides the kernel */

void proc_selftest(void);                            /* 'proctest' command */

#endif
