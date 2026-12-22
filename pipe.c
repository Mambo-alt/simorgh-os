#include "vfs.h"
#include "heap.h"
#include "kerrno.h"
#include "kstring.h"
#include "proc.h"

/* Anonymous pipe: a 4 KB ring buffer with a read end and a write end. */

#define PIPE_SIZE 4096

typedef struct pipe {
    unsigned char buf[PIPE_SIZE];
    unsigned int  head;            /* next byte to read */
    unsigned int  count;           /* bytes in the buffer */
    int           readers, writers;
    int           ends;            /* ends still alive (the pipe is freed at 0) */
} pipe_t;

typedef struct pnode {
    vnode_t  v;                    /* must be first */
    pipe_t  *p;
    int      is_read;
} pnode_t;

static unsigned int next_pipe_ino = 0x10000;
static const vnode_ops_t pipe_ops;

static int pipe_read(vnode_t *v, unsigned int off, void *buf, unsigned int n) {
    pipe_t *p = ((pnode_t *)v)->p;
    unsigned char *dst = (unsigned char *)buf;
    (void)off;
    if (n == 0) return 0;

    while (p->count == 0) {
        if (p->writers == 0) return 0;               /* end of file */
        if (proc_interrupted()) return -EINTR;
        proc_sleep(p);
    }
    unsigned int c = n < p->count ? n : p->count;
    for (unsigned int i = 0; i < c; i++) dst[i] = p->buf[(p->head + i) % PIPE_SIZE];
    p->head = (p->head + c) % PIPE_SIZE;
    p->count -= c;
    proc_wakeup(p);
    return (int)c;
}

static int pipe_write(vnode_t *v, unsigned int off, const void *buf, unsigned int n) {
    pipe_t *p = ((pnode_t *)v)->p;
    const unsigned char *src = (const unsigned char *)buf;
    unsigned int done = 0;
    (void)off;

    if (p->readers == 0) return -EPIPE;
    while (done < n) {
        while (p->count == PIPE_SIZE) {
            if (p->readers == 0) return done ? (int)done : -EPIPE;
            if (proc_interrupted()) return done ? (int)done : -EINTR;
            proc_wakeup(p);
            proc_sleep(p);
        }
        unsigned int room = PIPE_SIZE - p->count;
        unsigned int c = n - done < room ? n - done : room;
        for (unsigned int i = 0; i < c; i++) p->buf[(p->head + p->count + i) % PIPE_SIZE] = src[done + i];
        p->count += c;
        done += c;
        proc_wakeup(p);
    }
    return (int)done;
}

static void pipe_release(vnode_t *v) {
    pnode_t *pn = (pnode_t *)v;
    pipe_t *p = pn->p;
    if (pn->is_read) p->readers = 0; else p->writers = 0;
    proc_wakeup(p);
    if (--p->ends == 0) kfree(p);
    kfree(pn);
}

static const vnode_ops_t pipe_ops = {
    .read    = pipe_read,
    .write   = pipe_write,
    .release = pipe_release,
};

int pipe_create(vnode_t **rd, vnode_t **wr) {
    pipe_t *p = (pipe_t *)kcalloc(1, sizeof(pipe_t));
    pnode_t *r = (pnode_t *)kcalloc(1, sizeof(pnode_t));
    pnode_t *w = (pnode_t *)kcalloc(1, sizeof(pnode_t));
    if (!p || !r || !w) { kfree(p); kfree(r); kfree(w); return -ENOMEM; }

    p->readers = p->writers = 1;
    p->ends = 2;
    r->p = w->p = p;
    r->is_read = 1;
    r->v.type = w->v.type = VFS_PIPE;
    r->v.ops = w->v.ops = &pipe_ops;
    r->v.ino = next_pipe_ino++;
    w->v.ino = next_pipe_ino++;
    *rd = &r->v;
    *wr = &w->v;
    return 0;
}
