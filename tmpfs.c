#include "vfs.h"
#include "heap.h"
#include "kerrno.h"

/* tmpfs: a file system that lives in the kernel heap. Used for "/" until a
   disk file system exists, and later for /tmp. */

#define TMPFS_MAX_FILE (4u * 1024 * 1024)

typedef struct tdirent {
    struct tdirent *next;
    char            name[VFS_NAME_MAX];
    struct tnode   *node;
} tdirent_t;

typedef struct tnode {
    vnode_t        v;           /* must be first */
    struct tnode  *parent;
    int            nlink;       /* 1 while it has a name, 0 after unlink */
    unsigned char *data;
    unsigned int   cap;
    tdirent_t     *head;
} tnode_t;

static unsigned int next_ino = 1;
static const vnode_ops_t tmpfs_ops;

static int str_eq(const char *a, const char *b) {
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

static void str_copy(char *dst, const char *src) {
    int i = 0;
    while (src[i] && i < VFS_NAME_MAX - 1) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static tnode_t *new_node(int type, struct mount *m, tnode_t *parent) {
    tnode_t *n = (tnode_t *)kcalloc(1, sizeof(tnode_t));
    if (!n) return 0;
    n->v.type  = type;
    n->v.mount = m;
    n->v.ops   = &tmpfs_ops;
    n->v.ino   = next_ino++;
    n->v.mode  = (type == VFS_DIR) ? 0755 : 0644;   /* the VFS sets owner and real mode right after */
    n->nlink   = 1;
    n->parent  = parent;
    return n;
}

static void free_node(tnode_t *n) {
    kfree(n->data);
    kfree(n);
}

static int tmpfs_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    tnode_t *d = (tnode_t *)dir;
    if (str_eq(name, "..")) { *out = &d->parent->v; return 0; }
    for (tdirent_t *e = d->head; e; e = e->next) {
        if (str_eq(e->name, name)) { *out = &e->node->v; return 0; }
    }
    return -ENOENT;
}

static int tmpfs_create(vnode_t *dir, const char *name, int type, vnode_t **out) {
    tnode_t *d = (tnode_t *)dir;
    tdirent_t *last = 0;
    for (tdirent_t *e = d->head; e; e = e->next) {
        if (str_eq(e->name, name)) return -EEXIST;
        last = e;
    }
    tnode_t *n = new_node(type, dir->mount, d);
    tdirent_t *e = (tdirent_t *)kcalloc(1, sizeof(tdirent_t));
    if (!n || !e) { kfree(n); kfree(e); return -ENOMEM; }
    str_copy(e->name, name);
    e->node = n;
    if (last) last->next = e; else d->head = e;     /* keep creation order */
    *out = &n->v;
    return 0;
}

static int tmpfs_unlink(vnode_t *dir, const char *name) {
    tnode_t *d = (tnode_t *)dir;
    tdirent_t *prev = 0;
    for (tdirent_t *e = d->head; e; prev = e, e = e->next) {
        if (!str_eq(e->name, name)) continue;
        tnode_t *n = e->node;
        if (n->v.type == VFS_DIR && n->head) return -ENOTEMPTY;
        if (prev) prev->next = e->next; else d->head = e->next;
        kfree(e);
        n->nlink = 0;
        if (n->v.refs == 0) free_node(n);   /* else freed by release() */
        return 0;
    }
    return -ENOENT;
}

static int tmpfs_rename(vnode_t *odir, const char *oname, vnode_t *ndir, const char *nname) {
    tnode_t *od = (tnode_t *)odir, *nd = (tnode_t *)ndir;
    tdirent_t *prev = 0, *e;
    for (e = od->head; e; prev = e, e = e->next)
        if (str_eq(e->name, oname)) break;
    if (!e) return -ENOENT;

    /* a directory must not be moved into itself or below itself */
    if (e->node->v.type == VFS_DIR) {
        for (tnode_t *p = nd; p; p = p->parent)
            if (p == e->node) return -EINVAL;
    }

    if (od == nd) {                       /* same directory: just rename */
        str_copy(e->name, nname);
        return 0;
    }
    if (prev) prev->next = e->next; else od->head = e->next;
    e->next = 0;
    str_copy(e->name, nname);
    tdirent_t *last = nd->head;
    if (!last) nd->head = e;
    else { while (last->next) last = last->next; last->next = e; }
    e->node->parent = nd;
    return 0;
}

/* make sure the data buffer holds at least `need` bytes */
static int ensure_cap(tnode_t *t, unsigned int need) {
    if (need > TMPFS_MAX_FILE) return -EFBIG;
    if (need <= t->cap) return 0;
    unsigned int nc = t->cap ? t->cap : 64;
    while (nc < need) nc *= 2;
    unsigned char *p = (unsigned char *)krealloc(t->data, nc);
    if (!p) return -ENOSPC;
    t->data = p;
    t->cap = nc;
    return 0;
}

static int tmpfs_read(vnode_t *v, unsigned int off, void *buf, unsigned int n) {
    tnode_t *t = (tnode_t *)v;
    if (off >= v->size) return 0;
    if (n > v->size - off) n = v->size - off;
    unsigned char *dst = (unsigned char *)buf;
    for (unsigned int i = 0; i < n; i++) dst[i] = t->data[off + i];
    return (int)n;
}

static int tmpfs_write(vnode_t *v, unsigned int off, const void *buf, unsigned int n) {
    tnode_t *t = (tnode_t *)v;
    if (n == 0) return 0;
    if (off > TMPFS_MAX_FILE || n > TMPFS_MAX_FILE - off) return -EFBIG;
    unsigned int end = off + n;
    int r = ensure_cap(t, end);
    if (r < 0) return r;
    for (unsigned int i = v->size; i < off; i++) t->data[i] = 0;   /* gap reads as zeros */
    const unsigned char *src = (const unsigned char *)buf;
    for (unsigned int i = 0; i < n; i++) t->data[off + i] = src[i];
    if (end > v->size) v->size = end;
    return (int)n;
}

static int tmpfs_truncate(vnode_t *v, unsigned int size) {
    tnode_t *t = (tnode_t *)v;
    if (size > v->size) {
        int r = ensure_cap(t, size);
        if (r < 0) return r;
        for (unsigned int i = v->size; i < size; i++) t->data[i] = 0;
    }
    v->size = size;
    return 0;
}

static int tmpfs_readdir(vnode_t *dir, unsigned int index, vfs_dirent_t *out) {
    tnode_t *d = (tnode_t *)dir;
    tdirent_t *e = d->head;
    while (e && index > 0) { e = e->next; index--; }
    if (!e) return 1;
    str_copy(out->name, e->name);
    out->ino  = e->node->v.ino;
    out->type = e->node->v.type;
    return 0;
}

static void tmpfs_release(vnode_t *v) {
    tnode_t *t = (tnode_t *)v;
    if (t->nlink == 0) free_node(t);
}

static const vnode_ops_t tmpfs_ops = {
    .lookup   = tmpfs_lookup,
    .create   = tmpfs_create,
    .unlink   = tmpfs_unlink,
    .rename   = tmpfs_rename,
    .read     = tmpfs_read,
    .write    = tmpfs_write,
    .truncate = tmpfs_truncate,
    .readdir  = tmpfs_readdir,
    .release  = tmpfs_release,
};

static int tmpfs_mount(struct mount *m) {
    tnode_t *root = new_node(VFS_DIR, m, 0);
    if (!root) return -ENOMEM;
    root->parent = root;
    m->root = &root->v;
    return 0;
}

static void destroy_tree(tnode_t *n) {
    tdirent_t *e = n->head;
    while (e) {
        tdirent_t *next = e->next;
        destroy_tree(e->node);
        kfree(e);
        e = next;
    }
    free_node(n);
}

static void tmpfs_unmount(struct mount *m) {
    destroy_tree((tnode_t *)m->root);
    m->root = 0;
}

const fs_type_t tmpfs_type = {
    .name    = "tmpfs",
    .mount   = tmpfs_mount,
    .unmount = tmpfs_unmount,
};
