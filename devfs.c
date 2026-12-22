#include "vfs.h"
#include "console.h"
#include "kerrno.h"
#include "kstring.h"

/* /dev: a fixed set of device files. */

typedef struct dnode {
    vnode_t     v;                /* must be first */
    const char *name;
    int         kind;
} dnode_t;

enum { DEV_ROOT, DEV_CONSOLE, DEV_TTY, DEV_NULL, DEV_ZERO, DEV_URANDOM, DEV_RANDOM, DEV_COUNT };

static dnode_t nodes[DEV_COUNT] = {
    { .name = "",        .kind = DEV_ROOT    },
    { .name = "console", .kind = DEV_CONSOLE },
    { .name = "tty",     .kind = DEV_TTY     },
    { .name = "null",    .kind = DEV_NULL    },
    { .name = "zero",    .kind = DEV_ZERO    },
    { .name = "urandom", .kind = DEV_URANDOM },
    { .name = "random",  .kind = DEV_RANDOM  },
};

static const vnode_ops_t dev_ops;
static unsigned int rng_state = 0;

static unsigned int next_random(void) {
    if (rng_state == 0) {
        unsigned int lo, hi;
        __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
        rng_state = lo ^ (hi << 7) ^ 0x9E3779B9u;
        if (rng_state == 0) rng_state = 1;
    }
    rng_state ^= rng_state << 13;       /* xorshift32: not cryptographic */
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static int dev_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    (void)dir;
    if (name[0] == '.' && name[1] == '.' && name[2] == '\0') { *out = &nodes[DEV_ROOT].v; return 0; }
    for (int i = 1; i < DEV_COUNT; i++) {
        if (strcmp(nodes[i].name, name) == 0) { *out = &nodes[i].v; return 0; }
    }
    return -ENOENT;
}

static int dev_create(vnode_t *dir, const char *name, int type, vnode_t **out) {
    (void)dir; (void)name; (void)type; (void)out;
    return -EACCES;
}

static int dev_unlink(vnode_t *dir, const char *name) {
    (void)dir; (void)name;
    return -EACCES;
}

static int dev_readdir(vnode_t *dir, unsigned int index, vfs_dirent_t *out) {
    (void)dir;
    if (index + 1 >= DEV_COUNT) return 1;
    const char *n = nodes[index + 1].name;
    unsigned int i = 0;
    while (n[i] && i < VFS_NAME_MAX - 1) { out->name[i] = n[i]; i++; }
    out->name[i] = '\0';
    out->ino = nodes[index + 1].v.ino;
    out->type = VFS_CHR;
    return 0;
}

static int dev_read(vnode_t *v, unsigned int off, void *buf, unsigned int n) {
    dnode_t *d = (dnode_t *)v;
    unsigned char *p = (unsigned char *)buf;
    (void)off;
    switch (d->kind) {
        case DEV_CONSOLE:
        case DEV_TTY:
            return console_read(buf, n);
        case DEV_ZERO:
            for (unsigned int i = 0; i < n; i++) p[i] = 0;
            return (int)n;
        case DEV_URANDOM:
        case DEV_RANDOM:
            for (unsigned int i = 0; i < n; i++) p[i] = (unsigned char)(next_random() >> 11);
            return (int)n;
        default:                                   /* /dev/null */
            return 0;
    }
}

static int dev_write(vnode_t *v, unsigned int off, const void *buf, unsigned int n) {
    dnode_t *d = (dnode_t *)v;
    (void)off;
    if (d->kind == DEV_CONSOLE || d->kind == DEV_TTY) return console_write(buf, n);
    return (int)n;                                 /* null, zero and the random devices swallow data */
}

static int dev_truncate(vnode_t *v, unsigned int size) {
    (void)v; (void)size;
    return 0;
}

static const vnode_ops_t dev_ops = {
    .lookup   = dev_lookup,
    .create   = dev_create,
    .unlink   = dev_unlink,
    .read     = dev_read,
    .write    = dev_write,
    .truncate = dev_truncate,
    .readdir  = dev_readdir,
};

int devfs_isatty(vnode_t *v) {
    if (v->ops != &dev_ops) return 0;
    int k = ((dnode_t *)v)->kind;
    return k == DEV_CONSOLE || k == DEV_TTY;
}

static int devfs_mount(struct mount *m) {
    for (int i = 0; i < DEV_COUNT; i++) {
        nodes[i].v.type = (i == DEV_ROOT) ? VFS_DIR : VFS_CHR;
        nodes[i].v.ino = 0x20000 + (unsigned int)i;
        nodes[i].v.mode = (i == DEV_ROOT) ? 0755 : 0666;
        nodes[i].v.uid = nodes[i].v.gid = 0;
        nodes[i].v.mount = m;
        nodes[i].v.ops = &dev_ops;
        nodes[i].v.refs = 0;
        nodes[i].v.mounted = 0;
    }
    m->root = &nodes[DEV_ROOT].v;
    return 0;
}

static void devfs_unmount(struct mount *m) {
    m->root = 0;
}

const fs_type_t devfs_type = {
    .name    = "devfs",
    .mount   = devfs_mount,
    .unmount = devfs_unmount,
};
