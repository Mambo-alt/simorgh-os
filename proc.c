#include "proc.h"
#include "elf.h"
#include "vmm.h"
#include "pmm.h"
#include "heap.h"
#include "gdt.h"
#include "console.h"
#include "keyboard.h"
#include "timer.h"
#include "screen.h"
#include "fmt.h"
#include "kerrno.h"
#include "kstring.h"

#define SLICE_TICKS 4                    /* 4 / 128 s = about 31 ms */

extern char boot_stack_top[];            /* kernel_entry.asm */
extern void trap_return(void);           /* traps.asm */
extern void switch_context(unsigned int *save_sp, unsigned int new_sp);

static proc_t   procs[MAX_PROCS];
static fdtable_t boot_files;             /* descriptors of the kernel task before proc_init */
static int      next_pid = 1;
static int      slice = 0;

proc_t *current = 0;

fdtable_t *proc_fdtable(void) {
    return current ? &current->files : &boot_files;
}

/* who is asking: the VFS uses these for every permission check */
unsigned int proc_uid(void)   { return current ? (unsigned int)current->uid : 0; }
unsigned int proc_gid(void)   { return current ? (unsigned int)current->gid : 0; }
unsigned int proc_umask(void) { return current ? (unsigned int)current->umask : 022; }

static proc_t *proc_find(int pid) {
    for (int i = 0; i < MAX_PROCS; i++) {
        if (procs[i].state != P_UNUSED && procs[i].state != P_EMBRYO && procs[i].pid == pid) return &procs[i];
    }
    return 0;
}

void proc_init(void) {
    memset(procs, 0, sizeof(procs));
    proc_t *k = &procs[0];
    k->pid = 0;
    k->ppid = 0;
    k->state = P_READY;
    k->pgdir = vmm_kernel_pgdir();
    k->kstack_top = (unsigned int)boot_stack_top;
    memcpy(k->name, "kernel", 7);
    k->cwd[0] = '/';
    k->umask = 022;
    vfs_fdtable_clone(&k->files, &boot_files);
    current = k;
}

int proc_count(void) {
    int n = 0;
    for (int i = 1; i < MAX_PROCS; i++) if (procs[i].state != P_UNUSED) n++;
    return n;
}

/* ---------- scheduling ---------- */

void schedule(void) {
    proc_t *prev = current;
    proc_t *next = 0;
    int base = (int)(prev - procs);

    for (int i = 1; i <= MAX_PROCS; i++) {
        proc_t *p = &procs[(base + i) % MAX_PROCS];
        if (p->state == P_READY) { next = p; break; }
    }
    if (!next || next == prev) return;               /* nothing else to run */

    current = next;
    tss_set_kernel_stack(next->kstack_top);
    gdt_set_tls(next->tls_lo, next->tls_hi);
    if (next->pgdir != prev->pgdir) vmm_switch(next->pgdir);
    switch_context(&prev->ksp, next->ksp);
}

int proc_other_runnable(void) {
    for (int i = 1; i < MAX_PROCS; i++) if (procs[i].state == P_READY) return 1;
    return 0;
}

int proc_interrupted(void) {
    return current && current->killed != 0;
}

void proc_sleep(const void *chan) {
    if (current->pid == 0) {                          /* the kernel task never sleeps, it waits and polls */
        __asm__ volatile ("sti; hlt");
        return;
    }
    current->wait_chan = chan;
    current->state = P_SLEEP;
    schedule();
    current->wait_chan = 0;
}

void proc_sleep_ms(unsigned int ms) {
    if (current->pid == 0) return;
    unsigned int t = timer_ms() + ms;
    current->wake_ms = t ? t : 1;
    current->wait_chan = 0;
    current->state = P_SLEEP;
    schedule();
    current->wake_ms = 0;
}

void proc_wakeup(const void *chan) {
    for (int i = 1; i < MAX_PROCS; i++) {
        if (procs[i].state == P_SLEEP && procs[i].wait_chan == chan && chan != 0) procs[i].state = P_READY;
    }
}

void proc_tick(int from_user) {
    if (!current) return;
    unsigned int now = timer_ms();
    for (int i = 1; i < MAX_PROCS; i++) {
        proc_t *p = &procs[i];
        if (p->state == P_SLEEP && p->wake_ms && (int)(now - p->wake_ms) >= 0) {
            p->state = P_READY;
            p->wake_ms = 0;
        }
    }
    if (from_user && ++slice >= SLICE_TICKS) {
        slice = 0;
        schedule();
    }
}

/* ---------- creating processes ---------- */

static proc_t *proc_alloc(void) {
    for (int i = 1; i < MAX_PROCS; i++) {
        proc_t *p = &procs[i];
        if (p->state != P_UNUSED) continue;
        unsigned char *ks = (unsigned char *)kmalloc(KSTACK_SIZE);
        if (!ks) return 0;
        memset(p, 0, sizeof(*p));
        p->kstack = ks;
        p->kstack_top = (unsigned int)ks + KSTACK_SIZE;
        p->pid = next_pid++;
        p->state = P_EMBRYO;
        p->cwd[0] = '/';
        return p;
    }
    return 0;
}

static void proc_free_slot(proc_t *p) {
    kfree(p->kstack);
    memset(p, 0, sizeof(*p));
    p->state = P_UNUSED;
}

/* lay out the kernel stack so that the first switch to this process "returns" into user mode */
static void setup_kernel_stack(proc_t *p, const regs_t *frame) {
    regs_t *f = (regs_t *)(p->kstack_top - sizeof(regs_t));
    memcpy(f, frame, sizeof(regs_t));
    unsigned int *sp = (unsigned int *)f;
    *--sp = (unsigned int)trap_return;
    *--sp = 0x2;                                      /* eflags */
    *--sp = 0;                                        /* ebp */
    *--sp = 0;                                        /* ebx */
    *--sp = 0;                                        /* esi */
    *--sp = 0;                                        /* edi */
    p->ksp = (unsigned int)sp;
}

static void set_name(proc_t *p, const char *path) {
    const char *base = path;
    for (const char *c = path; *c; c++) if (*c == '/') base = c + 1;
    int i = 0;
    while (base[i] && i < 15) { p->name[i] = base[i]; i++; }
    p->name[i] = '\0';
}

static void user_frame(regs_t *r, unsigned int entry, unsigned int sp) {
    memset(r, 0, sizeof(*r));
    r->ds = r->es = r->fs = r->gs = SEL_USER_DATA;
    r->cs = SEL_USER_CODE;
    r->ss = SEL_USER_DATA;
    r->eflags = 0x202;                                /* interrupts on, IOPL 0 */
    r->eip = entry;
    r->useresp = sp;
}

int proc_spawn(const char *path, char *const argv[], int uid) {
    vnode_t *console;
    int r = vfs_resolve("/dev/console", &console);
    if (r < 0) return r;

    proc_t *p = proc_alloc();
    if (!p) return -EAGAIN;

    p->pgdir = vmm_new_pgdir();
    if (!p->pgdir) { proc_free_slot(p); return -ENOMEM; }

    elf_image_t img;
    img.uid = uid;
    img.gid = uid;
    char *noenv[1] = { 0 };
    r = elf_load(p->pgdir, path, argv, noenv, &img);
    if (r < 0) {
        vmm_free_pgdir(p->pgdir);
        proc_free_slot(p);
        return r;
    }

    for (int i = 0; i < 3; i++) {
        if (vfs_install(&p->files, console, O_RDWR, 0) < 0) {
            vfs_fdtable_close_all(&p->files);
            vmm_free_pgdir(p->pgdir);
            proc_free_slot(p);
            return -EMFILE;
        }
    }

    p->ppid = current->pid;
    p->uid = uid;
    p->gid = uid;
    p->umask = 022;
    p->brk_start = p->brk = img.brk;
    p->mmap_next = MMAP_TOP;
    p->stack_low = img.stack_low;
    set_name(p, path);

    regs_t frame;
    user_frame(&frame, img.entry, img.sp);
    setup_kernel_stack(p, &frame);
    p->state = P_READY;
    return p->pid;
}

int proc_fork(regs_t *r) {
    proc_t *p = proc_alloc();
    if (!p) return -EAGAIN;

    p->pgdir = vmm_new_pgdir();
    if (!p->pgdir) { proc_free_slot(p); return -ENOMEM; }
    if (vmm_clone_user(current->pgdir, p->pgdir) < 0) {
        vmm_free_pgdir(p->pgdir);
        proc_free_slot(p);
        return -ENOMEM;
    }

    p->ppid = current->pid;
    p->uid = current->uid;
    p->gid = current->gid;
    p->umask = current->umask;
    p->brk_start = current->brk_start;
    p->brk = current->brk;
    p->mmap_next = current->mmap_next;
    p->stack_low = current->stack_low;
    p->tls_lo = current->tls_lo;
    p->tls_hi = current->tls_hi;
    memcpy(p->name, current->name, sizeof(p->name));
    memcpy(p->cwd, current->cwd, sizeof(p->cwd));
    vfs_fdtable_clone(&p->files, &current->files);

    regs_t frame;
    memcpy(&frame, r, sizeof(frame));
    frame.eax = 0;                                    /* fork returns 0 in the child */
    setup_kernel_stack(p, &frame);
    p->state = P_READY;
    return p->pid;
}

int proc_exec(regs_t *r, const char *path, char *const argv[], char *const envp[]) {
    unsigned int newpd = vmm_new_pgdir();
    if (!newpd) return -ENOMEM;

    elf_image_t img;
    img.uid = current->uid;
    img.gid = current->gid;
    int rc = elf_load(newpd, path, argv, envp, &img);
    if (rc < 0) {
        vmm_free_pgdir(newpd);
        return rc;
    }

    unsigned int old = current->pgdir;                /* point of no return */
    current->pgdir = newpd;
    vmm_switch(newpd);
    vmm_free_pgdir(old);

    current->brk_start = current->brk = img.brk;
    current->mmap_next = MMAP_TOP;
    current->stack_low = img.stack_low;
    current->tls_lo = current->tls_hi = 0;
    gdt_set_tls(0, 0);
    set_name(current, path);

    user_frame(r, img.entry, img.sp);
    return 0;
}

/* ---------- ending processes ---------- */

void proc_exit(int status) {
    proc_t *p = current;

    vfs_fdtable_close_all(&p->files);

    unsigned int pd = p->pgdir;
    p->pgdir = vmm_kernel_pgdir();
    vmm_switch(p->pgdir);
    if (pd != vmm_kernel_pgdir()) vmm_free_pgdir(pd);

    for (int i = 1; i < MAX_PROCS; i++) {             /* children become orphans of the kernel */
        if (procs[i].state != P_UNUSED && procs[i].ppid == p->pid) procs[i].ppid = 0;
    }

    p->exit_status = status;
    p->state = P_ZOMBIE;

    proc_t *parent = proc_find(p->ppid);
    if (parent) proc_wakeup(parent);

    schedule();
    for (;;) __asm__ volatile ("cli; hlt");           /* a zombie is never scheduled again */
}

void proc_exit_signal(int sig) {
    proc_exit(sig & 0x7F);
}

int proc_kill(int pid, int sig) {
    proc_t *p = proc_find(pid);
    if (!p || p->state == P_ZOMBIE || pid == 0) return -ESRCH;
    if (sig == 0) return 0;
    if (sig == 17 || sig == 18 || sig == 28) return 0;     /* SIGCHLD, SIGCONT, SIGWINCH: ignored */
    p->killed = sig;
    if (p->state == P_SLEEP) p->state = P_READY;
    return 0;
}

static void reap(proc_t *p) {
    proc_free_slot(p);
}

int proc_waitpid(int pid, int *status, int options) {
    for (;;) {
        int have_child = 0;
        for (int i = 1; i < MAX_PROCS; i++) {
            proc_t *p = &procs[i];
            if (p->state == P_UNUSED || p->state == P_EMBRYO || p->ppid != current->pid) continue;
            if (pid > 0 && p->pid != pid) continue;
            have_child = 1;
            if (p->state == P_ZOMBIE) {
                int cp = p->pid;
                if (status) *status = p->exit_status;
                reap(p);
                return cp;
            }
        }
        if (!have_child) return -ECHILD;
        if (options & 1) return 0;                        /* WNOHANG */
        if (proc_interrupted()) return -EINTR;
        proc_sleep(current);
    }
}

void proc_reap_orphans(void) {
    for (int i = 1; i < MAX_PROCS; i++) {
        if (procs[i].state == P_ZOMBIE && procs[i].ppid == 0) reap(&procs[i]);
    }
}

int proc_grow_stack(unsigned int addr, unsigned int esp) {
    proc_t *p = current;
    if (!p->stack_low || addr >= p->stack_low || addr < USER_TOP - USER_STACK_MAX) return 0;
    if (addr + 65536 + 128 < esp) return 0;               /* too far below the stack pointer */
    unsigned int newlow = addr & ~(PAGE_SIZE - 1);
    for (unsigned int a = newlow; a < p->stack_low; a += PAGE_SIZE) {
        if (!vmm_pte(p->pgdir, a) && vmm_map_new(p->pgdir, a, PTE_W | PTE_U) < 0) return 0;
    }
    p->stack_low = newlow;
    return 1;
}

/* ---------- running a program from the shell ---------- */

int proc_run_foreground(const char *path, char *const argv[], int uid, int *status) {
    int pid = proc_spawn(path, argv, uid);
    if (pid < 0) return pid;

    console_set_foreground(pid);
    for (;;) {
        key_event_t ev;
        while (keyboard_poll(&ev)) console_input(&ev);

        proc_t *p = proc_find(pid);
        if (!p) { *status = 0; break; }
        if (p->state == P_ZOMBIE) {
            *status = p->exit_status;
            reap(p);
            break;
        }
        if (proc_other_runnable()) schedule();
        else __asm__ volatile ("sti; hlt");               /* wait for a key or the clock */
    }
    console_set_foreground(0);
    return 0;
}

/* ---------- self-test ---------- */

static int fail_count;

static void check(int cond, const char *what) {
    print("  ");
    print(cond ? "ok    " : "FAIL  ");
    print(what);
    print("\n");
    if (!cond) fail_count++;
}

void proc_selftest(void) {
    static const struct { const char *path; const char *arg; int status; const char *what; } cases[] = {
        { "/bin/hello",    0,         0,  "a program runs in ring 3 and exits" },
        { "/bin/forktest", 0,         0,  "fork gives the child its own memory" },
        { "/bin/exectest", 0,         0,  "fork, execve and waitpid work together" },
        { "/bin/pipetest", 0,         0,  "data travels through a pipe between processes" },
        { "/bin/memuser",  0,         0,  "brk, mmap, munmap and automatic stack growth work" },
        { "/bin/spin",     0,         0,  "a process that never yields is preempted and can be killed" },
        { "/bin/ls",       "/etc",    0,  "directories can be listed (getdents64)" },
        { "/bin/cat",      "/etc/motd", 0, "files can be read (open, read, write)" },
        { "/bin/crash",    0,         11, "writing to address 0 kills only that process" },
        { "/bin/crash",    "kernel",  11, "reading kernel memory from ring 3 is refused" },
        { "/bin/crash",    "priv",    11, "a privileged instruction in ring 3 is refused" },
        { "/bin/crash",    "div",     8,  "division by zero ends the process with SIGFPE" },
    };
    unsigned int frames0 = pmm_free_frames();
    unsigned int heap0 = heap_used_bytes();
    fail_count = 0;

    print("Process self-test:\n");
    for (unsigned int i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char *argv[3];
        const char *base = cases[i].path;
        for (const char *c = cases[i].path; *c; c++) if (*c == '/') base = c + 1;
        argv[0] = (char *)base;
        argv[1] = (char *)cases[i].arg;
        argv[2] = 0;
        int status = -1;
        int r = proc_run_foreground(cases[i].path, argv, 0, &status);
        check(r == 0 && status == cases[i].status, cases[i].what);
    }

    char *argv[2] = { "nothing", 0 };
    int status;
    check(proc_run_foreground("/bin/nothing", argv, 0, &status) == -ENOENT, "a missing program gives ENOENT");
    check(proc_run_foreground("/etc/motd", argv, 0, &status) == -EACCES, "a file without the execute bit cannot be run (EACCES)");
    vfs_chmod("/etc/motd", 0755);
    check(proc_run_foreground("/etc/motd", argv, 0, &status) == -ENOEXEC, "an executable text file is not a program (ENOEXEC)");
    vfs_chmod("/etc/motd", 0644);

    check(proc_count() == 0, "no process left behind");
    check(pmm_free_frames() == frames0, "no memory frames leaked");
    check(heap_used_bytes() == heap0, "no kernel heap leaked");

    print(fail_count ? "Process self-test: FAILED\n" : "Process self-test: PASSED\n");
}
