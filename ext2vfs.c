/* ext2vfs.c - the ext2 file system as a VFS driver.

   The library (lwext4) works with paths, so every vnode remembers its path inside the
   ext2 disk. Owner and permission bits are stored in the inode, so they survive reboots,
   and the VFS checks them the same way as on tmpfs. */

#include "vfs.h"
#include "heap.h"
#include "kerrno.h"
#include "kstring.h"
#include "screen.h"
#include "proc.h"
#include "ext2fs.h"
#include "fmt.h"

static int str_eq(const char *a, const char *b) {
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

static void str_copy(char *dst, const char *src) {
    while ((*dst++ = *src++)) { }
}

#define EXT2_MAX_NODES 1024

typedef struct enode {
    vnode_t       v;
    char          path[VFS_PATH_MAX];   /* inside the ext2 disk; "" is the root */
    int           dead;                 /* deleted: the vnode may still be held by an open file */
    struct enode *next;
} enode_t;

static enode_t *nodes = 0;
static int      node_count = 0;
static mount_t *the_mount = 0;
static const vnode_ops_t ext2_ops;

static void join(char *out, const char *dir, const char *name) {
    unsigned int n = 0;
    for (const char *q = dir; *q && n < VFS_PATH_MAX - 2; q++) out[n++] = *q;
    out[n++] = '/';
    for (const char *q = name; *q && n < VFS_PATH_MAX - 1; q++) out[n++] = *q;
    out[n] = '\0';
}

static void fill(enode_t *e, int type, unsigned int size, unsigned int mode,
                 unsigned int uid, unsigned int gid, unsigned int ino) {
    e->v.type = (type == EXT2_T_DIR) ? VFS_DIR : VFS_FILE;
    e->v.size = size;
    e->v.ino  = 0x30000 + ino;
    e->v.mode = mode;
    e->v.uid  = uid;
    e->v.gid  = gid;
}

/* the node for this path: reuse it if the VFS has seen it before, so one file is one vnode */
static enode_t *node_for(const char *path, int type, unsigned int size, unsigned int mode,
                         unsigned int uid, unsigned int gid, unsigned int ino) {
    for (enode_t *e = nodes; e; e = e->next) {
        if (!e->dead && str_eq(e->path, path)) {
            fill(e, type, size, mode, uid, gid, ino);
            return e;
        }
    }
    if (node_count >= EXT2_MAX_NODES) return 0;
    enode_t *e = (enode_t *)kcalloc(1, sizeof(enode_t));
    if (!e) return 0;
    str_copy(e->path, path);
    e->v.ops = &ext2_ops;
    e->v.mount = the_mount;
    fill(e, type, size, mode, uid, gid, ino);
    e->next = nodes;
    nodes = e;
    node_count++;
    return e;
}

static int stat_node(const char *path, enode_t **out) {
    int type;
    unsigned int size, mode, uid, gid, ino;
    int r = ext2_stat(path, &type, &size, &mode, &uid, &gid, &ino);
    if (r < 0) return r;
    enode_t *e = node_for(path, type, size, mode, uid, gid, ino);
    if (!e) return -ENOMEM;
    *out = e;
    return 0;
}

static int ext2_lookup(vnode_t *dir, const char *name, vnode_t **out) {
    enode_t *d = (enode_t *)dir;
    if (d->dead) return -ENOENT;
    char path[VFS_PATH_MAX];
    join(path, d->path, name);
    enode_t *e;
    int r = stat_node(path, &e);
    if (r < 0) return r;
    *out = &e->v;
    return 0;
}

static int ext2_create(vnode_t *dir, const char *name, int type, vnode_t **out) {
    enode_t *d = (enode_t *)dir;
    if (d->dead) return -ENOENT;
    char path[VFS_PATH_MAX];
    join(path, d->path, name);
    int r = (type == VFS_DIR) ? ext2_mkdir(path) : ext2_create_file(path);
    if (r < 0) return r;
    enode_t *e;
    r = stat_node(path, &e);
    if (r < 0) return r;
    *out = &e->v;
    return 0;
}

static int ext2_unlink(vnode_t *dir, const char *name) {
    enode_t *d = (enode_t *)dir;
    if (d->dead) return -ENOENT;
    char path[VFS_PATH_MAX];
    join(path, d->path, name);
    int type;
    unsigned int size, mode, uid, gid, ino;
    int r = ext2_stat(path, &type, &size, &mode, &uid, &gid, &ino);
    if (r < 0) return r;
    r = ext2_remove(path, type == EXT2_T_DIR);
    if (r < 0) return r;
    for (enode_t *e = nodes; e; e = e->next) {
        if (!e->dead && str_eq(e->path, path)) e->dead = 1;
    }
    return 0;
}

static int ext2_read_op(vnode_t *v, unsigned int off, void *buf, unsigned int n) {
    enode_t *e = (enode_t *)v;
    if (e->dead) return -ENOENT;
    if (off >= v->size) return 0;
    if (n > v->size - off) n = v->size - off;
    return ext2_read(e->path, off, buf, n);
}

static int ext2_write_op(vnode_t *v, unsigned int off, const void *buf, unsigned int n) {
    enode_t *e = (enode_t *)v;
    if (e->dead) return -ENOENT;
    if (n == 0) return 0;
    int r = ext2_write(e->path, off, buf, n);
    if (r < 0) return r;
    if (off + (unsigned int)r > v->size) v->size = off + (unsigned int)r;
    return r;
}

static int ext2_truncate_op(vnode_t *v, unsigned int size) {
    enode_t *e = (enode_t *)v;
    if (e->dead) return -ENOENT;
    int r = ext2_truncate(e->path, size);
    if (r < 0) return r;
    v->size = size;
    return 0;
}

static int ext2_readdir_op(vnode_t *dir, unsigned int index, vfs_dirent_t *out) {
    enode_t *d = (enode_t *)dir;
    if (d->dead) return 1;
    char name[256];
    int type;
    unsigned int ino;
    int r = ext2_readdir(d->path, index, name, &type, &ino);
    if (r != 0) return 1;                              /* end (or an error: stop listing) */
    unsigned int n = 0;
    for (; name[n] && n < VFS_NAME_MAX - 1; n++) out->name[n] = name[n];
    out->name[n] = '\0';
    out->ino  = 0x30000 + ino;
    out->type = (type == EXT2_T_DIR) ? VFS_DIR : VFS_FILE;
    return 0;
}

static void ext2_release_op(vnode_t *v) { (void)v; }

static int ext2_setattr_op(vnode_t *v) {
    enode_t *e = (enode_t *)v;
    if (e->dead) return -ENOENT;
    return ext2_set_attr(e->path, v->mode, v->uid, v->gid);
}

static const vnode_ops_t ext2_ops = {
    .lookup   = ext2_lookup,
    .create   = ext2_create,
    .unlink   = ext2_unlink,
    .read     = ext2_read_op,
    .write    = ext2_write_op,
    .truncate = ext2_truncate_op,
    .readdir  = ext2_readdir_op,
    .release  = ext2_release_op,
    .setattr  = ext2_setattr_op,
};

static int ext2_mount_fs(mount_t *m) {
    if (!ext2_is_mounted()) {
        int r = ext2_mount_rw();
        if (r < 0) return r;
    }
    the_mount = m;
    enode_t *root;
    int r = stat_node("", &root);
    if (r < 0) { ext2_unmount(); the_mount = 0; return r; }
    root->v.mount = m;
    m->root = &root->v;
    return 0;
}

static void ext2_unmount_fs(mount_t *m) {
    (void)m;
    while (nodes) {
        enode_t *e = nodes;
        nodes = e->next;
        kfree(e);
    }
    node_count = 0;
    the_mount = 0;
    ext2_unmount();
}

static const fs_type_t ext2_type = {
    .name = "ext2",
    .mount = ext2_mount_fs,
    .unmount = ext2_unmount_fs,
};

/* boot: register the file system and, if there is a second disk, put it on /home */
int ext2vfs_init(void) {
    vfs_register_fs(&ext2_type);
    if (!ext2_available()) {
        print("ext2: no second disk, /home lives in RAM and is lost at reboot\n");
        return -ENODEV;
    }
    int r = vfs_mount("/home", "ext2");
    if (r < 0) {
        print("ext2: the second disk could not be mounted (is it an ext2 disk?), /home stays in RAM\n");
        return r;
    }
    print("ext2: second disk mounted on /home, files there are kept across reboots\n");
    return 0;
}

/* ---------------- self-test: "ext2fstest" ---------------- */

static int failures, total;

static void check(int ok, const char *what) {
    total++;
    if (!ok) failures++;
    print(ok ? "[PASS] " : "[FAIL] ");
    print(what);
    print("\n");
}

static void as(int uid) { current->uid = uid; current->gid = uid; }

static int put_file(const char *path, int flags, const void *data, unsigned int n) {
    int fd = vfs_open_mode(path, flags, 0666);
    if (fd < 0) return fd;
    int r = vfs_write(fd, data, n);
    vfs_close(fd);
    return r;
}

static int same_bytes(const char *path, const void *data, unsigned int n) {
    static unsigned char buf[9000];
    if (n > sizeof(buf)) return 0;
    int fd = vfs_open(path, O_RDONLY);
    if (fd < 0) return 0;
    int r = vfs_read(fd, buf, sizeof(buf));
    vfs_close(fd);
    if (r != (int)n) return 0;
    const unsigned char *d = (const unsigned char *)data;
    for (unsigned int i = 0; i < n; i++) if (buf[i] != d[i]) return 0;
    return 1;
}

void ext2_fstest(void) {
    vfs_stat_t st;
    if (vfs_stat("/home", &st) != 0 || !ext2_is_mounted()) {
        print("[SKIP] /home is not on a second ext2 disk (start with 'make run2')\n");
        return;
    }
    int uid = current->uid, gid = current->gid;
    failures = 0;
    total = 0;
    static unsigned char big[5000], gap[9000];
    for (int i = 0; i < 5000; i++) big[i] = (unsigned char)(i * 7 + 3);

    as(0);
    vfs_unlink("/home/_e2/a.txt");
    vfs_unlink("/home/_e2/b.txt");
    vfs_rmdir("/home/_e2");

    check(vfs_mkdir_mode("/home/_e2", 0755) == 0, "create a directory on ext2");
    check(vfs_chown("/home/_e2", 1000, 1000) == 0 && vfs_chmod("/home/_e2", 0700) == 0, "chown and chmod it");
    check(vfs_stat("/home/_e2", &st) == 0 && st.uid == 1000 && st.mode == 0700, "owner and mode are read back from disk");

    as(1000);
    check(put_file("/home/_e2/a.txt", O_CREAT | O_WRONLY, "hello ext2", 10) == 10, "the owner writes a file");
    check(same_bytes("/home/_e2/a.txt", "hello ext2", 10), "the file reads back the same");
    check(put_file("/home/_e2/a.txt", O_WRONLY | O_TRUNC, big, 5000) == 5000 && same_bytes("/home/_e2/a.txt", big, 5000),
          "a 5000-byte file (several blocks) reads back byte for byte");

    int fd = vfs_open("/home/_e2/a.txt", O_WRONLY);
    vfs_lseek(fd, 8000, SEEK_SET);
    vfs_write(fd, "END!", 4);
    vfs_close(fd);
    check(vfs_stat("/home/_e2/a.txt", &st) == 0 && st.size == 8004, "writing past the end grows the file to 8004 bytes");
    fd = vfs_open("/home/_e2/a.txt", O_RDONLY);
    int got = vfs_read(fd, gap, sizeof(gap));
    vfs_close(fd);
    int zeros = got == 8004 && gap[5000] == 0 && gap[7999] == 0 && gap[8000] == 'E' && gap[0] == big[0];
    check(zeros, "the gap in between reads as zeros");

    check(put_file("/home/_e2/a.txt", O_WRONLY | O_TRUNC, "short", 5) == 5 && same_bytes("/home/_e2/a.txt", "short", 5),
          "O_TRUNC shrinks the file");
    check(vfs_chmod("/home/_e2/a.txt", 0600) == 0, "the owner can chmod");

    as(1001);
    check(vfs_open("/home/_e2/a.txt", O_RDONLY) == -EACCES, "another user is kept out by the 0700 directory");
    check(vfs_open_mode("/home/_e2/b.txt", O_CREAT | O_WRONLY, 0666) == -EACCES, "...and cannot create files in it");

    /* the real proof: unmount, mount again, everything must come from the disk */
    as(0);
    check(vfs_umount("/home") == 0, "unmount /home (everything is flushed to the disk)");
    check(vfs_mount("/home", "ext2") == 0, "mount it again");
    check(vfs_stat("/home/_e2/a.txt", &st) == 0 && st.size == 5 && st.mode == 0600 && st.uid == 1000,
          "after remounting: size, mode and owner are still there");
    check(same_bytes("/home/_e2/a.txt", "short", 5), "after remounting: the data is still there");

    as(1000);
    check(put_file("/home/_e2/b.txt", O_CREAT | O_WRONLY, "x", 1) == 1, "create a second file");
    as(0);
    check(vfs_rmdir("/home/_e2") == -ENOTEMPTY, "a directory with files in it cannot be removed");
    check(vfs_unlink("/home/_e2/a.txt") == 0 && vfs_unlink("/home/_e2/b.txt") == 0, "delete the files");
    check(vfs_stat("/home/_e2/a.txt", &st) == -ENOENT, "a deleted file is gone");
    check(vfs_rmdir("/home/_e2") == 0, "remove the empty directory");

    current->uid = uid;
    current->gid = gid;
    print(failures ? "ext2fstest: FAILED (" : "ext2fstest: PASSED (");
    print_dec((unsigned int)(total - failures)); print("/"); print_dec((unsigned int)total); print(" checks)\n");
}
